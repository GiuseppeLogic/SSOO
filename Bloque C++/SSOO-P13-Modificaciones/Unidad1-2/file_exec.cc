

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <expected>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <functional>
#include <iostream>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>


struct Options{
  std::string out_file{""};
  std::string comando{""};
  bool modo_force{false};
  bool capturar_errores{false};
  std::vector<std::string> inp_files;
};

enum ParseArgsErrors{
  unknown_option,
  missing_arguments,
  missing_obligatory_option
};

std::expected<void,std::system_error> system_error_from_errno(const std::string& contexto){
  return std::unexpected(std::system_error(errno,std::system_category(),std::move(contexto)));
}

std::expected<void,std::system_error> block_sigpipe(){
  sigset_t sigset;
  if (sigemptyset(&sigset) == -1 || sigaddset(&sigset,SIGPIPE) == -1  || sigprocmask(SIG_BLOCK,&sigset,nullptr) == -1){
    return system_error_from_errno("No se pudo bloquear SIGPIPE.");
  }

  return {};
}

std::optional<std::string> get_env(const std::string& var_name){
  char* contenido_var{getenv(var_name.c_str())};
  if (contenido_var != nullptr){
    return std::string(contenido_var);
  }

  return std::nullopt;
}


std::expected<Options,ParseArgsErrors> parse_arguments(int argc, char* argv[]){
  Options option;
  optind = 1;

  for (int opt; (opt = getopt(argc,argv,":c:feo:")) != -1;){
    switch (opt)
    {
    case 'o':
      option.out_file = optarg;
      break;
    case 'c':
      option.comando = optarg;
      break;
    case 'f':
      option.modo_force = true;
      break;
    case 'e':
      option.capturar_errores = true;
      break;
    case ':':
      return std::unexpected(ParseArgsErrors::missing_arguments);
    case '?':
    default:
      return std::unexpected(ParseArgsErrors::unknown_option);
    }
  }

    if (option.out_file.empty()){
      return std::unexpected(ParseArgsErrors::missing_obligatory_option);
    }

    if (option.comando.empty()){
      auto contenido_var{get_env("EXEC_CMD")};
      if (!contenido_var.has_value()){
        option.comando = "wc";
      }else{
        option.comando = contenido_var.value();
      }
    }

    int cantidad_argumento_posicionales{argc - optind};
    if (cantidad_argumento_posicionales == 0){
      return std::unexpected(ParseArgsErrors::missing_arguments);
    }

    for (int i = optind; i < argc; ++i){
      option.inp_files.emplace_back(std::string(argv[i]));
    }

    return option;
}

bool is_reg(const std::string& file_path){
  struct stat st;

  if (stat(file_path.c_str(),&st) == -1){
    return false;
  }

  return S_ISREG(st.st_mode);
}

bool are_same_file(const std::string& inp_path, const std::string& out_path){
  struct stat st_inp;
  struct stat st_out;

  if (stat(inp_path.c_str(),&st_inp) == -1){
    return false;
  }

  if (stat(out_path.c_str(),&st_out) == -1){
    return false;
  }

  return (st_inp.st_dev == st_out.st_dev) && (st_inp.st_ino == st_out.st_ino);
}


std::expected<void,std::system_error> validation_input(const Options& options){
  std::string output{options.out_file};
  bool out_existe{is_reg(output)};

  for (const std::string& input : options.inp_files){
    if (!is_reg(input)){
      errno = EINVAL;
      return system_error_from_errno("El archivo de entrada no es un regular o no existe.");
    }

    if (access(input.c_str(),R_OK) != 0){
      return system_error_from_errno("El usuario no tiene permisos de lectura sobre el archivo.");
    }

    if (out_existe){
      if (are_same_file(input,output)){
        errno = EINVAL;
        return system_error_from_errno("Algún archivo de entrada es igual a el archivo de salida.");
      }
    }
  }

  return {};
}

std::expected<std::string,std::system_error> find_command(std::string_view comando){
  if (comando.empty()){
    return std::unexpected(std::system_error(ENODATA,std::system_category(),"El comando está vacío."));
  }

  auto contenido_path{get_env("PATH")};
  if (!contenido_path.has_value()){
    return std::unexpected(system_error_from_errno("No se pudo acceder al contenido de la variable de entorno PATH.").error());
  }

  std::string_view path_view{contenido_path.value()};
  size_t start{0};

  while (true){
    size_t end{path_view.find(':',start)};
    std::string_view dir{(end == std::string_view::npos) ? path_view.substr(start) : path_view.substr(start, end - start)};

    std::filesystem::path candidato{(dir.empty()) ? "." : dir};
    candidato /= comando;
    std::string candidato_str{candidato.string()};

    if (is_reg(candidato_str) && access(candidato_str.c_str(),X_OK) == 0){
      return candidato_str;
    }

    if (end == std::string_view::npos){
      break;
    }

    start = end + 1;
  }

  errno = ENOENT;
  return  std::unexpected(system_error_from_errno("No se encontro el ejecutable del comando en la lista de directorios.").error());
}

bool read_data(int fd, std::vector<uint8_t>& buffer, size_t bytes_needed = 65536){
  size_t total_read{0};

  buffer.resize(bytes_needed);

  while (total_read < bytes_needed){
    ssize_t bytes_read{read(fd,buffer.data() + total_read, bytes_needed - total_read)};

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
  size_t total_written{0};

  while (total_written < buffer.size()){
    ssize_t bytes_written{write(fd,buffer.data() + total_written, buffer.size() - total_written)};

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
    
    total_written += static_cast<size_t>(bytes_written);
  }

  return true;
}



std::expected<void,std::system_error> file_exec(const Options& option, mode_t out_perms = 0644){
  mode_t old_mask{umask(0)};
  int fd_out;
  if (!option.modo_force){
    fd_out = open(option.out_file.c_str(),O_WRONLY | O_CREAT | O_EXCL,out_perms);
    if (fd_out == -1){
      if (errno == EEXIST){
        return system_error_from_errno("El archivo salida ya existe.");
      }

      return system_error_from_errno("Fallo en la apertura en el archivo de salida.");
    }
  }else{
    fd_out = open(option.out_file.c_str(),O_WRONLY | O_CREAT | O_TRUNC,out_perms);
    if (fd_out == -1){
      return system_error_from_errno("Fallo en la apertura en el archivo de salida.");
    }
  }
  umask(old_mask);

  auto comando{find_command(option.comando)};
  if (!comando.has_value()){
    close(fd_out);
    return std::unexpected(comando.error());
  }

  std::string comando_ruta{comando.value()};

  int pipe_fd[2];
  if (pipe(pipe_fd) == -1){
    auto resultado = system_error_from_errno("No se pudo abrir la tubería.");
    close(fd_out);
    return resultado;
  }

  std::fflush(nullptr);

  pid_t pid{fork()};

  if (pid == -1){
    auto resultado = system_error_from_errno("No se pudo abrir la tubería.");
    close(fd_out);
    close(pipe_fd[0]);
    close(pipe_fd[1]);
    return resultado;
  }

  if (pid == 0){
    close(pipe_fd[0]);
    close(fd_out);

    if (dup2(pipe_fd[1],STDOUT_FILENO) == -1){
      close(pipe_fd[1]);
      _exit(125);
    }

    if (option.capturar_errores){
      if (dup2(pipe_fd[1],STDERR_FILENO) == -1){
        close(pipe_fd[1]);
        _exit(125);
     }
    }

    close(pipe_fd[1]);

    sigset_t sigset;
    if (sigemptyset(&sigset) == -1 || sigprocmask(SIG_SETMASK,&sigset,nullptr) == -1){
      _exit(125);
    }

    std::vector<char*> argv_hijo;
    argv_hijo.emplace_back(const_cast<char*>(comando_ruta.c_str()));

    for (const std::string& entrada : option.inp_files) {
      argv_hijo.emplace_back(const_cast<char*>(entrada.c_str()));
    }
    argv_hijo.emplace_back(nullptr);

    execv(comando_ruta.c_str(), argv_hijo.data());
    if (errno == EACCES || errno == ENOEXEC){
      _exit(126);
    }

    _exit(127);
  }
  
  close(pipe_fd[1]);

  std::vector<uint8_t> buffer;
  std::expected<void,std::system_error> resultado;

  while (true){
    if(!read_data(pipe_fd[0],buffer)){
      resultado = system_error_from_errno("No se pudo realizar el proceso de lectura.");
      break;
    }

    if (buffer.empty()){
      break;
    }

    if(!write_data(fd_out,buffer)){
      resultado = system_error_from_errno("No se pudo realizar el proceso de escritura.");
      break;
    }
  }

  close(pipe_fd[0]);
  close(fd_out);

  int status = 0;
  pid_t wait_res = -1;
  do{
    wait_res = waitpid(pid,&status,0);
  }while(wait_res == -1 && errno == EINTR);

  if (wait_res == -1){
    if (resultado.has_value()){
      return system_error_from_errno("Error en la espera a que el hijo termine.");
    }

    return resultado;
  }

  if (WIFEXITED(status)){
    int exit_code{WEXITSTATUS(status)};

    if (exit_code == 0){
      return resultado;
    }

    if (exit_code == 126){
      return std::unexpected(std::system_error(EACCES,std::system_category(),"Sin permisos para ejecutar el comando."));
    }

    if (exit_code == 127){
      return std::unexpected(std::system_error(ENOENT,std::system_category(),"No se encontró el comando."));
    }

    return std::unexpected(std::system_error(EIO,std::system_category(),std::format("Error : El comando termino con código {}",exit_code)));
  }

  if(WIFSIGNALED(status)){
    int signal{WTERMSIG(status)};
    return std::unexpected(std::system_error(EIO,std::system_category(),std::format("Error : El comando termino con señal {}",signal)));
  }

  return std::unexpected(std::system_error(
  EIO, std::system_category(), "Error: Estado desconocido del proceso hijo."));
 
}


int main(int argc, char* argv[]){
  auto block = block_sigpipe();
  if (!block.has_value()){
    std::cerr << std::format("{} : {}",argv[0],block.error().what());
    return EXIT_FAILURE;
  }

  auto arguments{parse_arguments(argc,argv)};
  if (!arguments.has_value()){
    std::string arguments_error;
    switch (arguments.error())
    {
    case ParseArgsErrors::unknown_option:
      arguments_error = "Opción Desconocida.";
      break;
    case ParseArgsErrors::missing_obligatory_option:
      arguments_error = "La opción -o es obligatoria.";
      break;
    case ParseArgsErrors::missing_arguments:
      arguments_error = "Falta alguno de los argumentos.";
      break;
    default:
      arguments_error = "Opción Desconocida.";
      break;
    }
    std::cerr << std::format("{}: {}\n", argv[0], arguments_error);
    return EXIT_FAILURE;
  }

  Options option{arguments.value()};

  auto validation(validation_input(option));
  if (!validation.has_value()){
    std::cerr << std::format("{} : {}",argv[0],validation.error().what());
    return EXIT_FAILURE;
  }

  auto execution{file_exec(option)};
  if (!execution.has_value()){
    std::cerr << std::format("{} : {}",argv[0],execution.error().what());
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}

