#include<atomic>
#include<cerrno>
#include<csignal>
#include<ctime>
#include<cstring>
#include<charconv>
#include<cstddef>
#include<cstdint>
#include<cstdio>
#include<cstdlib>
#include<exception>
#include<expected>
#include<fcntl.h>
#include<format>
#include<functional>
#include<filesystem>
#include<iostream>
#include<optional>
#include<stop_token>
#include<string>
#include<string_view>
#include<sys/stat.h>
#include<sys/time.h>
#include<sys/wait.h>
#include<system_error>
#include<vector>
#include<thread>
#include<utility>
#include<unistd.h>

struct Options{
  std::string destino{""};
  std::vector<std::string> origenes;
  uint8_t byte{0};
  off_t desplazamiento{0};
};

enum class ParseErrosArgs{
  unknown_option,
  missing_arguments,
  invalid_arguments
};

struct Fileprogress{
  std::atomic<uintmax_t> bytes_leidos{0};
  std::atomic<uintmax_t> bytes_escritos{0};
  uintmax_t total_bytes{0};
  std::string origen;
};

std::expected<void,std::system_error> system_error_from_errno(std::string contexto){
  return std::unexpected(std::system_error(errno,std::system_category(),std::move(contexto)));
}

std::expected<Options,ParseErrosArgs> parse_arguments(int argc,char* argv[]){
  Options option;
  optind = 1;

  for (int opt; (opt = getopt(argc,argv,":f:s:")) != -1;){
    switch (opt)
    {
    case 'f':{
      off_t valor;
      std::string_view cadena{optarg};
      const char* begin{cadena.data()};
      const char* end{cadena.data() + cadena.size()};

      auto [ptr,ec] = std::from_chars(begin,end,valor);

      if (ec != std::errc() || ptr != end || valor < 0 || valor > 255){
        return std::unexpected(ParseErrosArgs::invalid_arguments);
      }

      option.byte = static_cast<uint8_t>(valor);
      break;
    }
    case 's':{
      off_t valor;
      std::string_view cadena{optarg};
      const char* begin{cadena.data()};
      const char* end{cadena.data() + cadena.size()};

      auto [ptr,ec] = std::from_chars(begin,end,valor);

      if (ec != std::errc() || ptr != end || valor < 0 ){
        return std::unexpected(ParseErrosArgs::invalid_arguments);
      }

      option.desplazamiento = valor;
      break;
    }
    case ':':
      return std::unexpected(ParseErrosArgs::missing_arguments);
    case '?':
    default:
      return std::unexpected(ParseErrosArgs::unknown_option);
    }
  }

  if ((argc - optind) < 2){
    return std::unexpected(ParseErrosArgs::missing_arguments);
  }

  option.destino = std::string(argv[optind]);
  for (int i = optind + 1; i < argc; ++i){
    option.origenes.emplace_back(std::string(argv[i]));
  }

  return option;
}

uintmax_t get_size(const std::string& path){
  struct stat st;

  if (stat(path.c_str(),&st) == -1){
    return 0;
  }

  return static_cast<uintmax_t>(st.st_size);
}

bool is_dir(const std::string& path){
  struct stat st;

  if (stat(path.c_str(),&st) == -1){
    return false;
  }

  return S_ISDIR(st.st_mode);
}

bool are_same_file(const std::string& destino_path,const std::string& origen_path){
  struct stat st_destino;
  struct stat st_origen;

  if (stat(destino_path.c_str(),&st_destino) == -1){
    return false;
  }

  if (stat(origen_path.c_str(),&st_origen) == -1){
    return false;
  }

  return (st_destino.st_dev == st_origen.st_dev) && (st_destino.st_ino == st_origen.st_ino);
}

std::expected<void,std::system_error> validate_input(const Options& option){
  
  if (is_dir(option.destino)){
    errno = EINVAL;
    return system_error_from_errno("La ruta destino no puede ser un directorio.");
  }

  for (const auto& origen : option.origenes){
    if (are_same_file(option.destino,origen)){
      errno = EINVAL;
      return system_error_from_errno("El archivo destino y uno de los archivos origenes son semejantes.");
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

    total_read += static_cast<std::size_t>(bytes_read);
  }

  buffer.resize(total_read);
  return true;
}

bool write_data(int fd,std::vector<uint8_t>& buffer){
  std::size_t total_write{0};

  while(total_write < buffer.size()){
    ssize_t bytes_write{write(fd,buffer.data() + total_write,buffer.size() - total_write)};

    if (bytes_write == -1){
      if (errno == EINTR){
        continue;
      }

      return false;
    }

    if (bytes_write == 0){
      errno = EIO;
      return false;
    }

    total_write += static_cast<std::size_t>(bytes_write);
  }

  return true;
}

std::expected<bool,std::system_error> copy_origen(Fileprogress& file, int fd,std::stop_token copy_token,std::atomic<bool>& paused,const uint8_t& target_byte,const off_t& desplazamiento){

  int fd_ori{open(file.origen.c_str(),O_RDONLY)};
  if (fd_ori == -1){
    std::cerr << std::format("byte_filter : No se pudo abrir alguno de los archivos origenes.");
    return false;
  }

  if (desplazamiento > 0){
    off_t desplazado{lseek(fd_ori,desplazamiento,SEEK_SET)};
    if (desplazado == -1){
      std::cerr << std::format("byte_filter : No se pudo desplazar el cursor del archivo origen.");
      close(fd_ori);
      return false;
    }
  }

  std::vector<uint8_t> buffer;

  while(true){
    if (copy_token.stop_requested()){
      close(fd_ori);
      return std::unexpected(std::system_error(ECANCELED,std::system_category()));
    }

    if(paused.load() == true){
      paused.wait(true);
    }

    if (copy_token.stop_requested()){
      close(fd_ori);
      return std::unexpected(std::system_error(ECANCELED,std::system_category()));
    }

    if (!read_data(fd_ori,buffer)){
      std::cerr << std::format("byte_filter : No se pudo leer en el archivo de origen.");
      close(fd_ori);
      return false;
    }

    file.bytes_leidos += buffer.size();

    if (buffer.empty()){
      break;
    }

    std::erase(buffer,target_byte);

    if (!write_data(fd,buffer)){
      close(fd_ori);
      return std::unexpected(system_error_from_errno("No se pudo escribir en el archivo destino.").error());
    }

    file.bytes_escritos += buffer.size();
  }

  if (close(fd_ori) == -1){
    std::cerr << "byte-filter : Error al intentar cerrar uno de los archivos origen.";
    return false;
  }

  return true;
}

void hilo_trabajador(std::vector<Fileprogress>& progress,std::atomic<bool>& paused,const Options& option,bool& failed,std::stop_token copy_token){
  try
  {
    if (copy_token.stop_requested()){
      std::cerr << "byte-filter : Operación cancelada.\n";
      return;
    }

    if (paused.load() == true){
      paused.wait(true);
    }

    if (copy_token.stop_requested()){
      std::cerr << "byte-filter : Operación cancelada.\n";
      return;
    }

    int fd_destino{open(option.destino.c_str(), O_WRONLY | O_CREAT | O_TRUNC,0644)};
    if (fd_destino == -1){
      std::cerr << "byte-filter : Error en la apertura del archivo destino.\n";
      failed = true;
      return;
    }

    for (auto& file_progress : progress){
      if (copy_token.stop_requested()){
        std::cerr << "byte-filter : Operación cancelada.\n";
        close(fd_destino);
        unlink(option.destino.c_str());
        return;
      }

      if (paused.load() == true){
        paused.wait(true);
      }

      if (copy_token.stop_requested()){
        std::cerr << "byte-filter : Operación cancelada.\n";
        close(fd_destino);
        unlink(option.destino.c_str());
        return;
      }

      auto copy{copy_origen(file_progress,fd_destino,copy_token,paused,option.byte,option.desplazamiento)};

      if (!copy.has_value()){
        if (copy.error().code().value() == ECANCELED){
          std::cerr << "byte-filter : Operación cancelada.\n";
          close(fd_destino);
          failed = true;
          unlink(option.destino.c_str());
          return;
        }

        std::cerr << std::format("byte-filter : {}.\n",copy.error().what());
        close(fd_destino);
        unlink(option.destino.c_str());
        failed = true;
        return;
      }

      if (!copy.value()){
        failed = true;
      }
    }

    if (close(fd_destino) == -1){
      std::cerr << "byte-filter : Error en la clausura del archivo destino.\n";
      failed = true;
      return;
    }
  }
  catch(const std::exception& e)
  {
    std::cerr << std::format("byte-filter : Error interno en el hilo trabajador - {}",e.what()) << '\n';
    failed = true;
  }catch(...){
    std::cerr << std::format("byte-filter : Error desconocido en el hilo trabajador.") << '\n';
    failed = true;
  }
}

void wait_for_signals(std::stop_token copy_token,std::stop_source copy_source,std::atomic<bool>& paused,const std::vector<Fileprogress>& progress,const sigset_t& sig){
  try
  {
    while(!copy_token.stop_requested()){
      siginfo_t info{};
      timespec time{.tv_sec = 0, .tv_nsec = 100'000'000};

      int signal = sigtimedwait(&sig,&info,&time);
      if (signal == -1){
        if (errno == EAGAIN || errno == EINTR){
          continue;
        }

        std::cerr << "byte-filter : Error en la espera de la llegada de las señales.\n";
        return;
      }

      if (signal == SIGINT || signal == SIGTERM){
        copy_source.request_stop();
        paused.store(false);
        paused.notify_all();
      }else if(signal == SIGUSR2){
        if (paused.load() == true){
          paused.store(false);
          paused.notify_all();
          std::cout << "byte-filter : Ejecución reanudada." << std::flush;
        }else{
          paused.store(true);
          std::cout << "byte-filter : Ejecución pausada." << std::flush;
        }
      }else if(signal == SIGUSR1){
        std::string salida;
        for (const Fileprogress& origen : progress ) {
          const std::uintmax_t escritos =
              origen.bytes_escritos.load(std::memory_order_relaxed);
          const std::uintmax_t leidos =
              origen.bytes_leidos.load(std::memory_order_relaxed);
          const std::uintmax_t totales = origen.total_bytes;
          const std::uintmax_t porcentaje =
              (totales > 0) ? ((leidos * 100) / totales) : 0;
          const std::string_view estado = paused.load() ? "PAUSADO" : "ACTIVO";
          salida += std::format("byte-filt [{}]: {}: {}/{} bytes ({}%), {} bytes escritos\n",
                                estado,
                                origen.origen,
                                leidos,
                                totales,
                                porcentaje,
                                escritos);
        }
        std::cout << salida << std::flush;
      }
    }
  }
  catch(const std::exception& e)
  {
    std::cerr << std::format("byte-filter : Error interno en el hilo de señales - {}",e.what()) << '\n';
    
  }catch(...){
    std::cerr << std::format("byte-filter : Error desconocido en el hilo de señales.") << '\n';
  }
}

std::expected<sigset_t,std::system_error> block_signal(){
  sigset_t sig;

  if (sigemptyset(&sig) == -1 || sigaddset(&sig,SIGINT) == -1 || sigaddset(&sig,SIGTERM) == -1 || sigaddset(&sig,SIGUSR1) == -1 || sigaddset(&sig,SIGUSR2) == -1 ){
    return std::unexpected(system_error_from_errno("No se pudo añadir las señales a interceptar.\n").error());
  }

  int error{pthread_sigmask(SIG_BLOCK,&sig,nullptr)};
  if (error != 0){
    errno = error;
    return std::unexpected(system_error_from_errno("No se pudo bloquear las señales a interceptar.\n").error());
  }

  return sig;
}


int main(int argc, char* argv[]){
  try
  {
    auto argumentos{parse_arguments(argc,argv)};
    if(!argumentos.has_value()){
      std::string error;
      switch (argumentos.error())
      {
      case ParseErrosArgs::missing_arguments:
        error = "Faltan argumentos.";
        break;
      case ParseErrosArgs::invalid_arguments:
        error = "Argumentos inválidos.";
        break;
      case ParseErrosArgs::unknown_option:
      default:
        error = "Opción desconocida.";
        break;
      }

      std::cerr << std::format("byte-filter : {}",error);
      return EXIT_FAILURE;
    }

    Options option{argumentos.value()};

    auto validar{validate_input(option)};
    if (!validar.has_value()){
      std::cerr << std::format("byte-filter : {}",validar.error().what());
      return EXIT_FAILURE;
    }

    auto block{block_signal()};
    if (!block.has_value()){
      std::cerr << std::format("byte-filter : {}",block.error().what());
      return EXIT_FAILURE;
    }

    sigset_t sig{block.value()};

    std::vector<Fileprogress> progress(option.origenes.size());
    for(int i{0}; i < progress.size(); ++i){
      progress[i].origen = option.origenes[i];
      uintmax_t tamaño_origen{get_size(option.origenes[i])};
      
      if (tamaño_origen <= option.desplazamiento){
        progress[i].total_bytes = 0;
      }else{
        progress[i].total_bytes = static_cast<std::uintmax_t>(tamaño_origen - option.desplazamiento);
      }
    }

    std::atomic<bool> paused{false};
    bool failed{false};
    std::stop_source copy_source;


    std::jthread hilo_sena(wait_for_signals,copy_source,std::ref(paused),std::cref(progress),std::cref(sig));


    {
      std::jthread hilo_trabajo(hilo_trabajador,std::ref(progress),std::ref(paused),std::cref(option),std::ref(failed),copy_source.get_token());
    }

    if (failed){
      return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
  }
  catch(const std::exception& e)
  {
    std::cerr << std::format("byte-filter : Error interno en el hilo principal - {}",e.what()) << '\n';
    return EXIT_FAILURE;
  }catch(...){
    std::cerr << std::format("byte-filter : Error desconocido en el hilo principal.") << '\n';
    return EXIT_FAILURE;
  }
}







