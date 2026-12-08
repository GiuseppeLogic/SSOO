#include<atomic>
#include<cerrno>
#include<csignal>
#include<cstring>
#include<charconv>
#include<cstddef>
#include<cstdint>
#include<cstdio>
#include<cstdlib>
#include<ctime>
#include<exception>
#include<expected>
#include<fcntl.h>
#include<filesystem>
#include<functional>
#include<format>
#include<iostream>
#include<optional>
#include<stop_token>
#include<string>
#include<string_view>
#include<sys/stat.h>
#include<sys/time.h>
#include<sys/wait.h>
#include<system_error>
#include<unistd.h>
#include<thread>
#include<vector>
#include<utility>

struct Options{
  std::string destino{""};
  uint8_t mascara{0};
  std::vector<std::string> origenes;
};

enum class ParseErrorArgs{
  unknown_option,
  missing_arguments,
  invalid_argument
};

struct FileProgress{
  std::string origen{""};
  std::atomic<uintmax_t> bytes_copied{0};
  uintmax_t total_bytes{0};
};

std::expected<void,std::system_error> system_error_from_errno(std::string contexto){
  return std::unexpected(std::system_error(errno,std::system_category(),std::move(contexto)));
}

std::expected<Options,ParseErrorArgs> parse_arguments(int argc,char* argv[]){
  Options option;
  optind = 1;

  for(int opt;(opt = getopt(argc,argv,":k:")) != -1;){
    switch (opt)
    {
    case 'k':{  
      std::string_view cadena = optarg;
      auto begin = cadena.data();
      auto end = cadena.data() + cadena.size(); 
      uint8_t valor{0};
      auto [ptr, ec] = std::from_chars(begin, end, valor);
      if (ec != std::errc() || ptr != end) {
        return std::unexpected(ParseErrorArgs::invalid_argument);
      }
      option.mascara = valor;

      break;
    }
    case ':':
      return std::unexpected(ParseErrorArgs::missing_arguments);
    case '?':
    default:
      return std::unexpected(ParseErrorArgs::unknown_option);
    }
  }

  int cantidad_argumentos_posicionales{argc - optind};
  if (cantidad_argumentos_posicionales < 2){
    return std::unexpected(ParseErrorArgs::missing_arguments);
  }

  option.destino = std::string(argv[optind]);
  
  for (int i = optind + 1; i < argc; ++i){
    option.origenes.emplace_back(std::string(argv[i]));
  }

  return option;
}


bool is_dir(const std::string& file_path){
  struct stat st;

  if (stat(file_path.c_str(),&st) == -1){
    return false;
  }

  return S_ISDIR(st.st_mode);
}


bool are_same_file(const std::string& dest_path,const std::string& ori_path){
  struct stat st_dest;
  struct stat st_ori;

  if (stat(dest_path.c_str(),&st_dest) == -1){
    return false;
  }

  if (stat(ori_path.c_str(),&st_ori) == -1){
    return false;
  }

  return (st_dest.st_dev == st_ori.st_dev) && (st_dest.st_ino == st_ori.st_ino);
}

uintmax_t get_size(const std::string& file_path){
  struct stat st;

  if (stat(file_path.c_str(),&st) == -1){
    return 0;
  }

  return static_cast<uintmax_t>(st.st_size);
}

std::expected<void,std::system_error> validar_entrada(const Options& option){
  std::string destino{option.destino};

  if (is_dir(destino)){
    errno = EINVAL;
    return system_error_from_errno("Error : La ruta destino es un directorio.");
  }

  for (const auto& origen :  option.origenes){
    if (are_same_file(destino,origen)){
      errno = EINVAL;
      return system_error_from_errno("Error : Algún archivo origen es igual a destino.");
    }
  }

  return {};
}

bool read_data(int fd,std::vector<uint8_t>& buffer, std::size_t bytes_needed = 131072){
  std::size_t total_read{0};

  buffer.resize(bytes_needed);

  while(total_read < bytes_needed){
    ssize_t bytes_read{read(fd,buffer.data() + total_read,bytes_needed - total_read)};

    if (bytes_read == -1){
      if (errno == EINTR){
        continue;
      }

      return false;
    }

    if (bytes_read == 0){
      break;
    }

    total_read += static_cast<size_t>(bytes_read);
  }

  buffer.resize(total_read);
  return true;
}

bool write_data(int fd, std::vector<uint8_t>& buffer){
  std::size_t total_written{0};

  while (total_written < buffer.size()){
    ssize_t bytes_written{write(fd,buffer.data() + total_written,buffer.size() - total_written)};

    if (bytes_written == -1){
      if (errno == EINTR){
        continue;
      }

      return false;
    }

    if (bytes_written == 0){
      errno = EIO;
      return false;
    }

    total_written += static_cast<std::size_t>(bytes_written);
  }

  return true;
}


std::expected<bool,std::system_error> copy_xor( uint8_t mascara, FileProgress& file,int fd,std::stop_token copy_token){
  int fd_ori{open(file.origen.c_str(),O_RDONLY)};
  if (fd_ori == -1){
    std::cerr << "xorcopy : No se ha podido abrir alguno de los archivos origen.\n";
    return false;
  }

  std::vector<uint8_t> buffer;

  while(true){
    if(copy_token.stop_requested()){
      close(fd_ori);
      return std::unexpected(std::system_error(ECANCELED,std::system_category()));
    }

    if (!read_data(fd_ori,buffer)){
      std::cerr << "xorcopy : Fallo en el proceso de lectura de un archivo origen.";
      close(fd_ori);
      return false;
    }

    if(buffer.empty()){
      break;
    }

    if (mascara != 0){
      for(auto& byte : buffer){
        byte ^= mascara;
      }
    }

    if (!write_data(fd,buffer)){
      close(fd_ori);
      return std::unexpected(system_error_from_errno("Se produjo un  fallo en el proceso de escritura del archivo destino.").error());
    } 

    file.bytes_copied += buffer.size();
  }

  if (close(fd_ori) == -1){
    std::cerr << "xorcopy : Fallo en el proceso de clausura de un archivo origen.";
    return false;
  }

  return true;
}

void hilo_trabajador(const  uint8_t& mascara ,const std::string& destino,std::vector<FileProgress>& progress, bool& failed, std::stop_token copy_token){
  try{
    if (copy_token.stop_requested()){
      std::cerr << "xorcopy : Operación cancelada.\n";
      failed = true;
      return;
    }

    int fd_dest{open(destino.c_str(), O_WRONLY | O_CREAT | O_TRUNC,0644)};
    if (fd_dest == -1){
      std::cerr << "xorcopy : No se pudo abrir el archivo destino.\n";
      failed = true;
      return;
    }

    for (auto& file_origen : progress){
      if (copy_token.stop_requested()){
        std::cerr << "xorcopy : Operación cancelada.\n";
        close(fd_dest);
        unlink(destino.c_str());
        failed = true;
        return; 
      }

      auto resultado = copy_xor(mascara,file_origen,fd_dest,copy_token);
      if (!resultado.has_value()){
        if (resultado.error().code().value() == ECANCELED){
          std::cerr << "xorcopy : Operación cancelada.\n";
          close(fd_dest);
          unlink(destino.c_str());
          failed = true;
          return; 
        }

        std::cerr << std::format("xorcopy : {}",resultado.error().what());
        close(fd_dest);
        unlink(destino.c_str());
        failed = true;
        return;
      }

      if(!resultado.value()){
        failed = true;
      }
    }

    if (close(fd_dest) == -1){
      std::cerr << "xorcopy : Error al abrir el archivo destino.\n";
      failed = true;
    }

  }catch(const std::exception& e){
    std::cerr << std::format("xorcopy : Se ha producido un error interno en el hilo de trabajo - {}.",e.what()) << '\n';
    failed = true;
  }catch (...){
    std::cerr << std::format("xorcopy : Se ha producido un error desconocido en el hilo de trabajo ") << '\n';
    failed = true;
  }
}

std::expected<sigset_t,std::system_error> block_signals(){
  sigset_t sig;

  if (sigemptyset(&sig) == -1 || sigaddset(&sig,SIGINT) == -1 || sigaddset(&sig,SIGUSR1) == -1 || sigaddset(&sig,SIGTERM) == -1){
    return std::unexpected(system_error_from_errno("Error al bloquear las señales a interceptar.").error());
  }

  int error = pthread_sigmask(SIG_BLOCK,&sig,nullptr);
  if (error != 0){
    return std::unexpected(std::system_error(error,std::system_category(),"Error al bloquear las señales en los hilos."));
  }

  return sig;
}


void wait_for_signals(std::stop_token copy_token, std::stop_source copy_source, sigset_t& sig,const std::vector<FileProgress>& progress){
  try{
    while(!copy_token.stop_requested()){
      siginfo_t info{};
      timespec time{.tv_sec = 0, .tv_nsec = 100'000'00};

      int signal = sigtimedwait(&sig,&info,&time);
      if (signal == -1){
        if (errno == EAGAIN || errno == EINTR){
          continue;
        }

      std::cerr << "xorcopy : Error en la espera de las señales.\n";
      return;
      }

      if (signal == SIGINT || signal == SIGTERM){
        copy_source.request_stop();
      }else if(signal == SIGUSR1){
        std::string salida;
        for (const FileProgress& origen_file : progress){
          std::string origen = origen_file.origen;
          uintmax_t total = origen_file.total_bytes;
          uintmax_t procesado = origen_file.bytes_copied.load();
          const std::uintmax_t porcentaje = (total > 0) ? ((procesado * 100) / total) : 0;
          salida += std::format("xorcopy: {}: {} de {} bytes ({}%)\n",
                                origen,
                                procesado,
                                total,
                                porcentaje);
        }
        std::cout << salida << std::flush;
      }
    }
  }catch(const std::exception& e){
    std::cerr << std::format("xorcopy : Se ha producido un error interno en el hilo de señales - {}.",e.what()) << '\n';
  }catch (...){
    std::cerr << std::format("xorcopy : Se ha producido un error desconocido en el hilo de señales. ") << '\n';
  }
}

int main(int argc, char* argv[]){
  try
  {
    auto argumentos{parse_arguments(argc,argv)};
    if (!argumentos.has_value()){
      std::string error;
      switch (argumentos.error())
      {
      case ParseErrorArgs::missing_arguments:
        error = "Faltan argumentos.";
        break;
      case ParseErrorArgs::invalid_argument:
        error = "Argumento inválido.";
        break;
      case ParseErrorArgs::unknown_option:
      default:
        error = "Opción desconocida.";
        break;
      }

      std::cerr << std::format("xorcopy : {}",error);
      return EXIT_FAILURE;
    }

    Options option{argumentos.value()};

    auto validation{validar_entrada(option)};
    if (!validation.has_value()){
      std::cerr << std::format("xorcopy : {}",validation.error().what());
      return EXIT_FAILURE;
    }

    auto block{block_signals()};
    if (!block.has_value()){
      std::cerr << std::format("xorcopy : {}",block.error().what());
      return EXIT_FAILURE;
    }

    sigset_t sig{block.value()};

    std::vector<FileProgress> progress(option.origenes.size());
    for (int i{0}; i < option.origenes.size(); ++i){
      progress[i].origen = option.origenes[i];
      progress[i].total_bytes = get_size(option.origenes[i]);
    }

    bool failed{false};
    std::stop_source copy_source;

    

    std::jthread hilo_senal(wait_for_signals,copy_source,std::ref(sig),std::cref(progress));


    {
      std::jthread hilo_trabajo(hilo_trabajador,std::cref(option.mascara),std::cref(option.destino),std::ref(progress), std::ref(failed),copy_source.get_token());
    }

    if (failed){
      return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;

  }
  catch(const std::exception& e)
  {
    std::cerr << std::format("xorcopy : Se ha producido un error interno en el hilo principal - {}.",e.what()) << '\n';
    return EXIT_FAILURE;
  }catch(...){
    std::cerr << std::format("xorcopy : Se ha producido un error interno en el hilo principal") << '\n';
    return EXIT_FAILURE;
  }
  
  
}