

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
#include <charconv>
#include <cstring>



struct Options{
  std::string command_1{""};
  std::string command_2{""};
  int desplazamiento{0};
  bool modo_append{false};
  std::string output_file{""};
  std::string var_env{""};
  std::string name_var{""};
  std::string value_var{""};
  std::string input_file;
};

enum class ParseErrorArgs{
  unknown_option,
  missing_arguments,
  missing_obligatory_options,
  invalid_arguments
};

std::optional<std::string> get_env(std::string var_name){
  char* contenido_var{getenv(var_name.c_str())};

  if (contenido_var != nullptr){
    return std::string(contenido_var);
  }

  return std::nullopt;
}

std::expected<void,std::system_error> system_error_from_errno(std::string contexto){
  return std::unexpected(std::system_error(errno,std::system_category(),std::move(contexto)));
}

std::expected<Options,ParseErrorArgs> parse_arguments(int argc, char* argv[]){
  Options option;
  optind = 1;

  for (int opt; (opt = getopt(argc,argv,":1:2:s:e:ao:")) != -1;){
    switch (opt){
      case '1':
        option.command_1 = optarg;
        break;
      case '2':
        option.command_2 = optarg;
        break;
      case 's': {
        std::string_view cadena{optarg};
        off_t valor{0};
        const char* begin{cadena.data()};
        const char* end{cadena.data() + cadena.size()};
        auto [ptr,ec] = std::from_chars(begin,end,valor);

        if (ec != std::errc() || ptr != end || valor < 0){
          return std::unexpected(ParseErrorArgs::invalid_arguments);
        }

        option.desplazamiento = valor;
        break;
      }
      case 'a':
        option.modo_append = true;
        break;
      case 'o':
        option.output_file = optarg;
        break;
      case 'e': {
        std::string var_env{optarg};
        const auto pos = var_env.find('=');
        if (pos == std::string::npos || pos == 0) {
          return std::unexpected(ParseErrorArgs::invalid_arguments);
        }
        option.var_env = std::move(var_env);
        option.name_var = var_env.substr(0,pos);
        option.value_var = var_env.substr(pos + 1);
        break;
      }
      case ':':
        return std::unexpected(ParseErrorArgs::missing_arguments);
      case '?':
      default:
        return std::unexpected(ParseErrorArgs::unknown_option);
    }
  }

  if (option.output_file.empty() || option.command_1.empty()){
    return std::unexpected(ParseErrorArgs::missing_obligatory_options);
  }

  if (option.command_2.empty()){
    auto contenido_var{get_env("PIPE_CMD2")};
    if (!contenido_var.has_value()){
      option.command_2 = "cat";
    }else{
      option.command_2 = contenido_var.value();
    }

    int cantidad_argumentos_posicionales{argc - optind};
    if (cantidad_argumentos_posicionales == 0){
      return std::unexpected(ParseErrorArgs::missing_arguments);
    }

    option.input_file = std::string(argv[optind + 1]);
  }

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

  return (st_inp.st_dev == st_out.st_dev) && (st_out.st_ino == st_inp.st_ino);
}

std::optional<int> get_size(const std::string& file_path){
  struct stat st;

  if (stat(file_path.c_str(),&st) == -1){
    return std::nullopt;
  }
  
  return st.st_size;
}

std::expected<void,std::system_error> validate_input(const Options& option){
  std::string output{option.output_file};
  std::string input{option.input_file};

  bool output_is_reg{is_reg(output)};

  if (!is_reg(input) || access(input.c_str(),R_OK) != 0){
    errno = EINVAL;
    return system_error_from_errno("El archivo de entrada no existe o no tenemos permisos de lectura.");
  }

  auto size_input_file{get_size(input)};
  if (!size_input_file.has_value()){
    return system_error_from_errno("No se pudo obtener el tamaño del archivo de entrada.");
  }

  if (option.desplazamiento > size_input_file.value()){
    errno = EINVAL;
    return system_error_from_errno("El desplazamiento no puede ser mayor que el tamaño del archivo de entrada.");
  }

  if (output_is_reg){
    if (are_same_file(output,input)){
      errno = EINVAL;
      return system_error_from_errno("El archivo de salida y entrada son semejantes.");
    }
  }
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


std::expected<void,std::system_error> pipe_chain(const Options& option, mode_t out_perms = 0644){
  
  if (!option.name_var.empty()){
    if (setenv(option.name_var.c_str(),option.value_var.c_str(),1) == -1){
    return system_error_from_errno("No se pudo setear la variable de entorno.");
    }
  }
  
  int fd_inp{open(option.input_file.c_str(),O_RDONLY)};
  if (fd_inp == -1){
    return system_error_from_errno("No se pudo abrir el archivo de entrada.");
  }

  if (option.desplazamiento != 0){
    off_t desplazamiento = lseek(fd_inp,option.desplazamiento,SEEK_SET);
    if (desplazamiento == -1){
        auto resultado = system_error_from_errno("No se pudo sumar el desplzamiento.");
        close(fd_inp);
        return resultado ;
    }
  }
  

  mode_t old_mask{umask(0)};
  int fd_out{open(option.output_file.c_str(), O_WRONLY | O_CREAT | (option.modo_append ? O_APPEND : O_TRUNC),out_perms)};
  umask(old_mask);

  if (fd_out == -1){
    auto resultado = system_error_from_errno("No se pudo abrir el archivo de salida.");
    close(fd_inp);
    return resultado;
  }

  auto comando_1{find_command(option.command_1)};
  if (!comando_1.has_value()){
    auto resultado = system_error_from_errno("No se pudo encontrar la ruta del primer comando.");
    close(fd_inp);
    close(fd_out);
    return resultado;
  }

  auto comando_2{find_command(option.command_2)};
  if (!comando_2.has_value()){
    auto resultado = system_error_from_errno("No se pudo encontrar la ruta del segundo comando.");
    close(fd_inp);
    close(fd_out);
    return resultado;
  }

  std::string comando_1_path{comando_1.value()};
  std::string comando_2_path{comando_2.value()};

  int pipe_fd[2];
  if (pipe(pipe_fd) == -1){
    auto resultado = system_error_from_errno("No se pudo abrir la tubería.");
    close(fd_inp);
    close(fd_out);
    return resultado;
  }

  std::fflush(nullptr);

  pid_t pid_1{fork()};
  if (pid_1 == -1){
    auto resultado = system_error_from_errno("No se pudo crear el primer proceso hijo.");
    close(fd_inp);
    close(fd_out);
    close(pipe_fd[0]);
    close(pipe_fd[1]);
    return resultado;
  }

  if (pid_1 == 0){
    close(fd_out);
    close(pipe_fd[0]);

    if (dup2(fd_inp,STDIN_FILENO) == -1){
      close(fd_inp);
      close(pipe_fd[1]);
      _exit(125);
    }

    close(fd_inp);

    if (dup2(pipe_fd[1],STDOUT_FILENO) == -1){
      close(pipe_fd[1]);
      _exit(125);
    }

    close(pipe_fd[1]);

    sigset_t sigst;
    if (sigemptyset(&sigst) == -1 || sigprocmask(SIG_SETMASK,&sigst,nullptr) == -1){
      _exit(125);
    }

    char* argv_hijo_1[]{
      const_cast<char*>(comando_1_path.c_str()),
      const_cast<char*>(option.input_file.c_str()),
      nullptr
    };

    execv(comando_1_path.c_str())


  }



  






}