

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
  std::string command{""};
  bool modo_append{false};
  std::string output_file{""};
  std::vector<std::string> input_files;
};

enum class ParseArgsError{
  unknown_option,
  missing_arguments,
  missing_output_option
};

std::expected<void,std::system_error> system_error_from_errno(std::string contexto){
  return std::unexpected(std::system_error(errno,std::system_category(),std::move(contexto)));
}

std::optional<std::string> get_env(std::string var_name){
  char* contenido{getenv(var_name.c_str())};
  if (contenido != nullptr){
    return std::string(contenido);
  }

  return std::nullopt;
}

bool is_reg(const std::string& file_path){
  struct stat st;

  if (stat(file_path.c_str(),&st) == -1){
    return false;
  }

  return S_ISREG(st.st_mode);
}

bool are_same_file(const std::string& inp_path,const std::string& out_path){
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

std::expected<Options,ParseArgsError> parse_args(int argc, char* argv[]){
  Options option;
  optind = 1;
  
  for(int opt; (opt = getopt(argc,argv,":c:ao:")) != -1;){
    switch (opt)
    {
    case 'o':
      option.output_file = optarg;
      break;
    case 'a':
      option.modo_append = true;
      break;
    case 'c':
      option.command = optarg;
      break;
    case ':':
      return std::unexpected(ParseArgsError::missing_arguments);
    case '?':
    default:
      return std::unexpected(ParseArgsError::unknown_option);
    }
  }

  if (option.output_file.empty()){
    return std::unexpected(ParseArgsError::missing_output_option);
  }

  if (option.command.empty()){
    auto contenido_FILTER_CMD = get_env("FILTER_CMD");

    if (!contenido_FILTER_CMD.has_value()){
      option.command = "cat";
    }else{
        option.command = contenido_FILTER_CMD.value();

    }

  }

  int cantidad_argumentos_posicionales{argc - optind};
  
  if (cantidad_argumentos_posicionales == 0){
    return std::unexpected(ParseArgsError::missing_arguments);
  }

  for(int i = optind; i < argc; ++i){
    option.input_files.emplace_back(std::string(argv[i]));
  }

  return option;
}

std::expected<void,std::system_error> input_validation(const Options& option){
  std::string salida{option.output_file};
  bool salida_existe{is_reg(salida)};

  for (const std::string& entrada : option.input_files){
    if(!is_reg(entrada)){
      errno = EINVAL;
      return system_error_from_errno("Error: No existe uno de los archivos de entrada o no es regular.");
    }

    if (salida_existe){
      if (are_same_file(entrada,salida)){
        errno = EINVAL;
        return system_error_from_errno("Error: Algun archivo de entrada es semejante al de salida.");
      }
    }
  }

  return {};
}

bool read_data(int fd, std::vector<uint8_t>& buffer, std::size_t bytes_needed = 65536){
  std::size_t total_read{0};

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

    total_read += static_cast<std::size_t>(bytes_read);
  }

  buffer.resize(total_read);
  return true;
}

bool write_data(int fd,const std::vector<uint8_t>& buffer){
  std::size_t total_written{0};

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

    total_written += static_cast<std::size_t>(bytes_written);
  }

  return true;
}

std::expected<void,std::system_error> copy_file(int in_fd, int out_fd){
  std::vector<uint8_t> buffer;
  std::expected<void,std::system_error> resultado{};

  while (true){
    if (!read_data(in_fd,buffer)){
      resultado = system_error_from_errno("Error: Fallo en el proceso de lectura.");
      break;
    } 

    if (buffer.empty()){
      break;
    }

    if (!write_data(out_fd,buffer)){
      resultado = system_error_from_errno("Error: Fallo en el proceso de escritura.");
      break;
    } 
  }

  return resultado;
}

std::expected<std::string,std::system_error> find_command(std::string_view command){
  std::size_t ind_barra_diagonal{command.find('/',0)};

  if (ind_barra_diagonal != std::string_view::npos){
    std::string comando_str{command};

    if (access(comando_str.c_str(),X_OK) == 0){
      return comando_str;
    }
  }else{
    auto contenido_PATH{get_env("PATH")};

    if (!contenido_PATH.has_value()){
      errno = ENOENT;
      return std::unexpected(system_error_from_errno("Error: La variable de entorno PATH está vacía.").error());
    }

    std::string_view path_view{contenido_PATH.value()};
    size_t start{0};

    while (true){
      size_t end{path_view.find(':',start)};

      std::string_view dir{(end == std::string_view::npos) ? path_view.substr(start) : path_view.substr(start,end - start)};

      std::filesystem::path candidate{dir.empty() ? "." : dir};
      candidate /= command;
      std::string command_str{candidate.string()};
      
      if (is_reg(command_str) && access(command_str.c_str(),X_OK) == 0){
        return command_str;
      }

      if (end == std::string_view::npos) {
        break;
      }
      start = end + 1;
    }
  }

  errno = ENOENT;
  return std::unexpected(system_error_from_errno("Error: El comando no existe en ningún directorio.").error());
}

std::expected<void,std::system_error> block_sigpipe(){
  sigset_t sigset;
  if (sigemptyset(&sigset) == -1 || sigaddset(&sigset,SIGPIPE) == -1 || sigprocmask(SIG_BLOCK,&sigset,nullptr) == -1){
    return system_error_from_errno("Error: No se pudo bloquear la señal SIGPIPE.");
  }

  return {};
}

std::expected<void, std::system_error> filter_text(const Options& option, mode_t out_perms = 0644) {
  const int flags = O_WRONLY | O_CREAT | (option.modo_append ? O_APPEND : O_TRUNC);
  const mode_t old_umask{umask(0)};
  int fd_out = open(option.output_file.c_str(), flags, out_perms);
  umask(old_umask);

  if (fd_out == -1) {
    return system_error_from_errno("Error: No se pudo abrir el archivo de salida.");
  }

  int pipefd[2];
  if (pipe(pipefd) == -1) {
    auto err{system_error_from_errno("Error: No se pudo crear la tubería anónima.")};
    close(fd_out);
    return err;
  }

  std::fflush(nullptr);

  pid_t pid{fork()};
  if (pid == -1) {
    auto err{system_error_from_errno("Error: No se pudo crear el proceso hijo.")};
    close(pipefd[0]);
    close(pipefd[1]);
    close(fd_out);
    return err;
  }

  if (pid == 0) {
    close(pipefd[1]);

    if (dup2(pipefd[0], STDIN_FILENO) == -1) {
      close(pipefd[0]);
      close(fd_out);
      _exit(125);
    }
    close(pipefd[0]);

    if (dup2(fd_out, STDOUT_FILENO) == -1) {
      close(fd_out);
      _exit(125);
    }
    close(fd_out);

    sigset_t empty_set;
    if (sigemptyset(&empty_set) == -1 ||
        sigprocmask(SIG_SETMASK, &empty_set, nullptr) == -1) {
      _exit(125);
    }

    auto comando{find_command(option.command)};
    if (!comando.has_value()) {
      _exit(127);
    }

    std::string comando_path{comando.value()};
    char* argv_hijo[] = {const_cast<char*>(comando_path.c_str()), nullptr};

    execv(comando_path.c_str(), argv_hijo);
    if (errno == EACCES || errno == ENOEXEC) {
      _exit(126);
    }
    _exit(127);
  }

  // Proceso padre
  close(pipefd[0]);
  close(fd_out);

  std::expected<void, std::system_error> resultado{};

  for (const std::string& entrada : option.input_files) {
    int in_fd{open(entrada.c_str(), O_RDONLY)};
    if (in_fd == -1) {
      resultado = system_error_from_errno("Error: No se pudo abrir " + entrada);
      break;
    }

    resultado = copy_file(in_fd, pipefd[1]);
    close(in_fd);

    if (!resultado.has_value()) {
      break;
    }
  }

  close(pipefd[1]);

  int status = 0;
  pid_t wait_res = -1;
  do {
    wait_res = waitpid(pid, &status, 0);
  } while (wait_res == -1 && errno == EINTR);

  if (wait_res == -1) {
    if (resultado.has_value()) {
      return system_error_from_errno("Error al esperar al proceso hijo.");
    }
    return resultado;
  }

  if (WIFEXITED(status)) {
    int exit_code = WEXITSTATUS(status);
    if (exit_code == 0) {
      return resultado;
    }
    if (exit_code == 127) {
      return std::unexpected(std::system_error(
          ENOENT, std::system_category(), "Error: No se encontró el comando."));
    }
    if (exit_code == 126) {
      return std::unexpected(std::system_error(
          EACCES, std::system_category(), "Error: Sin permisos para ejecutar el comando."));
    }
    return std::unexpected(std::system_error(
        EIO, std::system_category(),
        std::format("Error: El comando terminó con código {}", exit_code)));
  }

  if (WIFSIGNALED(status)) {
    int signal_num = WTERMSIG(status);
    return std::unexpected(std::system_error(
        EIO, std::system_category(),
        std::format("Error: El comando terminó por la señal {}", signal_num)));
  }

  return std::unexpected(std::system_error(
      EIO, std::system_category(), "Error: Estado desconocido del proceso hijo."));
}

int main(int argc,char* argv[]){
  auto block{block_sigpipe()};
  if(!block.has_value()){
    std::cerr << std::format("{}: {}\n", argv[0], block.error().what());
    return EXIT_FAILURE;
  }

  auto arguments{parse_args(argc,argv)};
  if (!arguments.has_value()){
    std::string arguments_error;
    switch (arguments.error())
    {
    case ParseArgsError::unknown_option:
      arguments_error = "Opción Desconocida.";
      break;
    case ParseArgsError::missing_output_option:
      arguments_error = "La opción -o es obligatoria.";
      break;
    case ParseArgsError::missing_arguments:
      arguments_error = "Falta alguno de los argumentos.";
      break;
    default:
      arguments_error = "Opción Desconocida.";
      break;
    }
    std::cerr << std::format("{}: {}\n", argv[0], arguments_error);
    return EXIT_FAILURE;
  }

  Options options{arguments.value()};

  auto valid_arguments{input_validation(options)};
  if (!valid_arguments.has_value()){
    std::cerr << std::format("{}: {}\n", argv[0], valid_arguments.error().what());
    return EXIT_FAILURE;
  }

  auto filter{filter_text(options)};
  if (!filter.has_value()){
    std::cerr << std::format("{}: {}\n", argv[0], filter.error().what());
    return EXIT_FAILURE;
  }


  return EXIT_SUCCESS;
}

