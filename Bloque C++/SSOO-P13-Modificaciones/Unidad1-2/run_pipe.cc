#include<atomic>
#include<cerrno>
#include<csignal>
#include<ctime>
#include<cstring>
#include<charconv>
#include<cstddef>
#include<cstdio>
#include<cstdint>
#include<cstdlib>
#include<expected>
#include<exception>
#include<fcntl.h>
#include<functional>
#include<format>
#include<filesystem>
#include<iostream>
#include<optional>
#include<stop_token>
#include<string>
#include<string_view>
#include<sys/time.h>
#include<sys/wait.h>
#include<sys/stat.h>
#include<system_error>
#include<utility>
#include<vector>
#include<thread>
#include<unistd.h>

struct Options{
  std::string salida{""};
  std::string comando_nombre{""};
  std::string comando_ruta{""};
  std::string entrada{""};
  off_t desplazamiento{0};
};

enum class ParseErrorArgs{
  unknown_option,
  missing_arguments,
  invalid_argument,
  too_many_arguments
};


std::expected<void,std::system_error> system_error_from_errno(std::string contexto){
  return std::unexpected(std::system_error(errno,std::system_category(),std::move(contexto)));
}

std::expected<Options,ParseErrorArgs> parse_arguments(int argc,char* argv[]){
  Options option;
  optind = 1;

  for (int opt; (opt = getopt(argc,argv,":o:s:")) != -1;){
    switch (opt)
    {
    case 'o':
      option.salida = optarg;
      break;
    case 's':{
      off_t valor;
      std::string_view argumento{optarg};
      const char* start = argumento.data();
      const char* end{argumento.data() + argumento.size()};

      auto [ptr,ec] = std::from_chars(start,end,valor);

      if (ec != std::errc() || ptr != end || valor < 0){
        return std::unexpected(ParseErrorArgs::invalid_argument);
      }

      option.desplazamiento = valor;
      break;
    }
    case ':':
      return std::unexpected(ParseErrorArgs::missing_arguments);
    case '?':
    default:
      return std::unexpected(ParseErrorArgs::unknown_option);
    }
  }

  if (option.entrada.empty()){
    return std::unexpected(ParseErrorArgs::missing_arguments);
  }

  if ((argc - optind) < 2){
    return std::unexpected(ParseErrorArgs::missing_arguments);
  }

  if ((argc - optind) > 2){
    return std::unexpected(ParseErrorArgs::too_many_arguments);
  }

  option.comando_nombre = std::string(argv[optind]);
  option.entrada = std::string(argv[optind + 1]);

  return option;
}


bool is_reg(const std::string& file_path){
  struct stat st;

  if (stat(file_path.c_str(),&st) == -1){
    return false;
  }

  return S_ISREG(st.st_mode);
}


uintmax_t get_size(const std::string& file_path){
  struct stat st;

  if (stat(file_path.c_str(),&st) == -1){
    return false;
  }

  return static_cast<uintmax_t>(st.st_size);
}


bool are_same_file(const std::string& entrada_ruta,const std::string& salida_ruta){
  struct stat st_entrada;
  struct stat st_salida;

  if (stat(entrada_ruta.c_str(),&st_entrada) == -1){
    return false;
  }

  if (stat(salida_ruta.c_str(),&st_salida) == -1){
    return false;
  }

  return (st_entrada.st_dev == st_salida.st_dev)  && (st_entrada.st_ino == st_salida.st_ino);
}

std::expected<void,std::system_error> validate_input(const Options& option){

  if (!is_reg(option.entrada) || access(option.entrada.c_str(),R_OK) == -1){
    errno = EINVAL;
    return system_error_from_errno("El archivo de entrada no existe o no tiene permisos de lectura.");
  }

  if (option.desplazamiento > get_size(option.entrada)){
    errno = EINVAL;
    return system_error_from_errno("El desplazamiento es mayor que el tamaño del archiva de entrada.");
  }


  if (are_same_file(option.entrada,option.salida)){
    errno = EINVAL;
    return system_error_from_errno("El archivo de entrada y salida son el mismo.");
  }

  return {};
}

std::optional<std::string> get_env(const std::string& var_name){
  char* contenido{getenv(var_name.c_str())};

  if (contenido != nullptr){
    return std::string(contenido);
  }

  return std::nullopt;
}

std::expected<void,std::system_error> find_command(Options& option){
  std::string comando{option.comando_nombre};
  
  if (comando.empty()){
    errno = ENODATA;
    return system_error_from_errno("El contenido del nombre del comando está vacio.");
  }

  if (comando.find('/') != std::string::npos){
    if(!is_reg(comando) || access(comando.c_str(),X_OK) == -1){
      errno = ENOENT;
      return system_error_from_errno("El ejecutable del comando no es regular o no tiene permisos de ejecución.");
    }

    option.comando_ruta = comando;
    return {};
  }else{
    auto contenido_path{get_env("PATH")};

    if (!contenido_path.has_value()){
      return system_error_from_errno("El contenido de la variable de entorno está vacío.");
    }

    std::string_view path_view{contenido_path.value()};
    std::size_t start{0};

    while(true){
      std::size_t end{path_view.find(':',start)};
      std::string_view dir{(end == std::string_view::npos) ? path_view.substr(start) : path_view.substr(start, end - start)};

      std::filesystem::path candidato{(dir.empty()) ? "." : dir};
      candidato /= comando;
      std::string candidato_str{candidato.string()};

      if(is_reg(candidato_str) && access(candidato_str.c_str(),X_OK) == 0){
        option.comando_ruta = candidato_str;
        return {};
      }

      if (end == std::string_view::npos){
        break;
      }

      start = end + 1;
    }

    errno = ENOENT;
    return system_error_from_errno("No existe el ejecutable en ningún directorio de PATH.");
  }
}

bool read_data(int fd, std::vector<uint8_t>& buffer, std::size_t bytes_needed = 131072){
    std::size_t total_read{0};

    buffer.resize(bytes_needed);

    while (total_read < bytes_needed){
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

std::expected<void,std::system_error> block_sigpipe(){
  sigset_t sig;
  if (sigemptyset(&sig) == -1 || sigaddset(&sig,SIGPIPE) == -1 || sigprocmask(SIG_BLOCK,&sig,nullptr) == -1){
    return system_error_from_errno("Fallo al bloquear la señal SIGPIPE.");
  }

  return {};
}

bool write_data(int fd, std::vector<uint8_t>& buffer){
    std::size_t total_write{0};

    while (total_write <  buffer.size()){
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


std::expected<void,std::system_error> run_pipe( Options& option){
  int fd_entr{open(option.entrada.c_str(),O_RDONLY)};
  if (fd_entr == -1){
    return system_error_from_errno("No se pudo abrir el archivo de entrada.");
  }

  if (option.desplazamiento > 0){
    off_t desplazado = lseek(fd_entr,option.desplazamiento,SEEK_SET);
    if (desplazado == -1){
      auto resultado = system_error_from_errno("No se pudo realizar el desplazamiento del cursor.");
      close(fd_entr);
      return resultado;
    }
  }

  mode_t old_mask{umask(0)};
  int fd_out{open(option.salida.c_str(),O_WRONLY | O_CREAT | O_TRUNC,0644)};
  umask(old_mask);

  if (fd_out == -1){
    auto resultado = system_error_from_errno("No se pudo realizar el desplazamiento del cursor.");
    close(fd_entr);
    return resultado;
  }

  int pipe_fd[2];
  if (pipe(pipe_fd) == -1){
    auto resultado = system_error_from_errno("Fallo al crear la tubería.");
    close(fd_entr);
    close(fd_out);
    return resultado;
  }

  std::fflush(nullptr);

  pid_t pid{fork()};
  if (pid == -1){
    auto resultado = system_error_from_errno("Fallo al crear el proceso hijo.");
    close(fd_entr);
    close(fd_out);
    close(pipe_fd[0]);
    close(pipe_fd[1]);
    return resultado;
  }

  if (pid == 0){
    close(fd_out);
    close(pipe_fd[0]);

    if (dup2(fd_entr,STDIN_FILENO) == -1){
      _exit(125);
    }

    close(fd_entr);

    if (dup2(pipe_fd[1],STDOUT_FILENO) == -1){
      _exit(125);
    }

    close(pipe_fd[1]);

    sigset_t sig;
    if (sigemptyset(&sig) == -1 || sigprocmask(SIG_SETMASK,&sig,nullptr) == -1){
      _exit(125);
    }
    

    char* argv_hijo[]{
      const_cast<char*>(option.comando_ruta.c_str()),
      nullptr
    };

    execv(option.comando_ruta.c_str(),argv_hijo);

    if (errno == EACCES || errno == ENOEXEC){
      _exit(126);
    }

    if (errno == ENOENT){
      _exit(127);
    }

    _exit(125);
  }

  close(fd_entr);
  close(pipe_fd[1]);

  std::vector<uint8_t> buffer;
  std::expected<void,std::system_error> resultado;
  int bytes_escritos{0};

  while(true){
    if (!read_data(pipe_fd[0],buffer)){
      resultado = system_error_from_errno("Fallo en el proceso de lectura.");
      break;
    }

    if (buffer.empty()){
      break;
    }

    if(!write_data(fd_out,buffer)){
      resultado = system_error_from_errno("Fallo en el proceso de escritura.");
      break;
    }

    bytes_escritos += buffer.size();
  }

  close(pipe_fd[0]);
  close(fd_out);

  int status{0};
  pid_t wait_res{-1};
  do
  {
    wait_res = waitpid(pid,&status,0);
  } while (wait_res == -1 && errno == EINTR);

  if (wait_res == -1){
    if (resultado.has_value()){
      return system_error_from_errno("Error en la espera de la terminación del proceso hijo.");
    }

    return resultado;
  }

  if(!resultado.has_value()){
    return resultado;
  }

  if(WIFEXITED(status)){
    int exit_code{WEXITSTATUS(status)};
    if (exit_code == 127) {
      return std::unexpected(std::system_error(
          ENOENT, std::system_category(), "Error: No se encontró el comando."));
    }
    if (exit_code == 126) {
      return std::unexpected(std::system_error(
          EACCES, std::system_category(), "Error: Sin permisos para ejecutar el comando."));
    }
    if (exit_code !=0){
       return std::unexpected(std::system_error(
        EIO, std::system_category(),
        std::format("Error: El comando terminó con código {}", exit_code)));
    }
  }else if(WIFSIGNALED(status)){
    int exit_signal{WTERMSIG(status)};
    return std::unexpected(std::system_error(EIO,std::system_category(),std::format("El comando fue interrumpido por la señal {}",exit_signal)));
  }
  
  std::cout << std::format("run-pipe: {} bytes escritos en {} .\n",bytes_escritos,option.salida);
  return {};
}


int main(int argc,char* argv[]){
  auto block{block_sigpipe()};
  if (!block.has_value()){
    std::cerr << std::format("run-pipe : {}\n",block.error().what());
    return EXIT_FAILURE;
  }

  auto arguments{parse_arguments(argc,argv)};
  if (!arguments.has_value()){
    std::string error;
    switch (arguments.error())
    {
    case ParseErrorArgs::invalid_argument:
      error = "run-pipe : Argumento inválido.\n";
      break;
    case ParseErrorArgs::missing_arguments:
      error = "run-pipe : Faltan argumentos.\n";
      break;
    case ParseErrorArgs::too_many_arguments:
      error = "run-pipe : Muchos argumentos.\n";
      break;
    case ParseErrorArgs::unknown_option:
    default:
      error = "run-pipe : Opción desconocida.\n";
      break;
    }

    std::cerr << std::format("run-pipe : {}",error);
    return EXIT_FAILURE;
  }

  Options option{arguments.value()};

  auto validar{validate_input(option)};
  if (!validar.has_value()){
    std::cerr << std::format("run-pipe : {}\n",validar.error().what());
    return EXIT_FAILURE;
  }

  auto comando{find_command(option)};
  if (!comando.has_value()){
    std::cerr << std::format("run-pipe : {}\n",comando.error().what());
    return EXIT_FAILURE;
  }

  auto pipe{run_pipe(option)};
  if(!pipe.has_value()){
    std::cerr << std::format("run-pipe : {}\n",pipe.error().what());
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}

