#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <vector>

struct Options {
  enum class ModeTypes {
    CLIENT,
    SERVER,
    NONE
  };

  std::string directorio_salida{};
  std::string comando_nombre{};
  std::string comando_ruta{};
  ModeTypes modo_uso{ModeTypes::NONE};
  pid_t pid{-1};
  std::string entrada{};
};

enum class ParseErrorsArgs {
  missing_arguments,
  unknown_option,
  multiple_mode_option,
  missing_obligatory_options,
  invalid_arguments
};

std::expected<void, std::system_error> system_error_from_errno(std::string contexto) {
  return std::unexpected(std::system_error(errno, std::system_category(), std::move(contexto)));
}

std::optional<std::string> get_env(const std::string& var_name) {
  char* contenido{std::getenv(var_name.c_str())};
  if (contenido != nullptr) {
    return std::string(contenido);
  }
  return std::nullopt;
}

std::expected<Options, ParseErrorsArgs> get_arguments(int argc, char* argv[]) {
  Options option;
  optind = 1;

  for (int opt; (opt = getopt(argc, argv, ":d:p:c:")) != -1;) {
    switch (opt) {
      case 'd': {
        if (option.modo_uso != Options::ModeTypes::NONE) {
          return std::unexpected(ParseErrorsArgs::multiple_mode_option);
        }
        option.modo_uso = Options::ModeTypes::SERVER;
        option.directorio_salida = optarg;
        break;
      }
      case 'p': {
        if (option.modo_uso != Options::ModeTypes::NONE) {
          return std::unexpected(ParseErrorsArgs::multiple_mode_option);
        }
        option.modo_uso = Options::ModeTypes::CLIENT;

        std::string_view argumento{optarg};
        pid_t valor{0};
        const char* begin{argumento.data()};
        const char* end{argumento.data() + argumento.size()};
        auto [ptr, ec] = std::from_chars(begin, end, valor);

        if (ec != std::errc() || ptr != end || valor <= 0) {
          return std::unexpected(ParseErrorsArgs::invalid_arguments);
        }
        option.pid = valor;
        break;
      }
      case 'c': {
        option.comando_nombre = optarg;
        break;
      }
      case ':':
        return std::unexpected(ParseErrorsArgs::missing_arguments);
      case '?':
      default:
        return std::unexpected(ParseErrorsArgs::unknown_option);
    }
  }

  if (option.modo_uso == Options::ModeTypes::NONE) {
    return std::unexpected(ParseErrorsArgs::missing_obligatory_options);
  }

  const int argumentos_posicionales{argc - optind};

  if (option.modo_uso == Options::ModeTypes::CLIENT) {
    if (!option.comando_nombre.empty() || argumentos_posicionales != 0) {
      return std::unexpected(ParseErrorsArgs::invalid_arguments);
    }
    return option;
  }

  // Modo SERVER
  if (option.comando_nombre.empty()) {
    auto contenido_var{get_env("RUNNER_CMD")};
    option.comando_nombre = contenido_var.value_or("cat");
  }

  if (argumentos_posicionales == 0) {
    return std::unexpected(ParseErrorsArgs::missing_arguments);
  }
  if (argumentos_posicionales > 1) {
    return std::unexpected(ParseErrorsArgs::invalid_arguments);
  }

  option.entrada = argv[optind];
  return option;
}

std::expected<void, std::system_error> send_signal(const Options& option) {
  if (kill(option.pid, SIGUSR1) == -1) {
    if (errno == ESRCH) {
      return system_error_from_errno("El proceso no existe.");
    }
    if (errno == EPERM) {
      return system_error_from_errno("No hay permisos suficientes.");
    }
    return system_error_from_errno("No se pudo enviar la señal SIGUSR1.");
  }
  return {};
}

bool is_directory(const std::string& path) {
  struct stat st{};
  if (stat(path.c_str(), &st) == -1) {
    return false;
  }
  return S_ISDIR(st.st_mode);
}

bool is_reg(const std::string& path) {
  struct stat st{};
  if (stat(path.c_str(), &st) == -1) {
    return false;
  }
  return S_ISREG(st.st_mode);
}

std::expected<std::string, std::system_error> find_command(std::string_view command) {
  if (command.empty()) {
    return std::unexpected(
        std::system_error(EINVAL, std::system_category(), "El comando no puede estar vacío."));
  }

  if (command.find('/') != std::string_view::npos) {
    std::string comando_str{command};
    if (is_reg(comando_str) && access(comando_str.c_str(), X_OK) == 0) {
      return comando_str;
    }
    return std::unexpected(
        std::system_error(ENOENT, std::system_category(), "No se encontró el ejecutable indicado."));
  }

  auto contenido_path = get_env("PATH");
  if (!contenido_path.has_value()) {
    return std::unexpected(std::system_error(
        ENOENT, std::system_category(), "No se pudo obtener la variable de entorno PATH."));
  }

  std::string_view path_view{contenido_path.value()};
  std::size_t start{0};

  while (true) {
    std::size_t end{path_view.find(':', start)};
    std::string_view dir{
        (end == std::string_view::npos) ? path_view.substr(start) : path_view.substr(start, end - start)};

    std::filesystem::path candidato{dir.empty() ? "." : dir};
    candidato /= command;
    std::string candidato_str{candidato.string()};

    if (is_reg(candidato_str) && access(candidato_str.c_str(), X_OK) == 0) {
      return candidato_str;
    }

    if (end == std::string_view::npos) {
      break;
    }
    start = end + 1;
  }

  return std::unexpected(std::system_error(
      ENOENT, std::system_category(), "No se pudo obtener la ruta del ejecutable del comando."));
}

std::expected<void, std::system_error> validation_input(Options& option) {
  if (!is_directory(option.directorio_salida) ||
      access(option.directorio_salida.c_str(), X_OK | W_OK) == -1) {
    errno = EINVAL;
    return system_error_from_errno("El directorio de salida no existe o no es accesible.");
  }

  if (!is_reg(option.entrada) || access(option.entrada.c_str(), R_OK) == -1) {
    errno = EINVAL;
    return system_error_from_errno("El archivo de entrada no es regular o no es accesible.");
  }

  auto comando_path{find_command(option.comando_nombre)};
  if (!comando_path.has_value()) {
    return std::unexpected(comando_path.error());
  }

  option.comando_ruta = std::move(comando_path.value());
  return {};
}

bool write_data(int fd, std::string_view data) {
  std::size_t total_written{0};

  while (total_written < data.size()) {
    ssize_t bytes_written{write(fd, data.data() + total_written, data.size() - total_written)};

    if (bytes_written == -1) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }

    if (bytes_written == 0) {
      errno = EIO;
      return false;
    }

    total_written += static_cast<std::size_t>(bytes_written);
  }

  return true;
}

std::expected<sigset_t, std::system_error> block_signals() {
  sigset_t sigst{};
  if (sigemptyset(&sigst) == -1 || sigaddset(&sigst, SIGINT) == -1 ||
      sigaddset(&sigst, SIGUSR1) == -1 || sigaddset(&sigst, SIGUSR2) == -1 ||
      sigaddset(&sigst, SIGTERM) == -1 || sigprocmask(SIG_BLOCK, &sigst, nullptr) == -1) {
    return std::unexpected(
        system_error_from_errno("No se pudieron bloquear las señales a interceptar.").error());
  }
  return sigst;
}

std::expected<void, std::system_error> server_cliente(const Options& option,
                                                      mode_t log_perms = 0644) {
  auto block = block_signals();
  if (!block.has_value()) {
    return std::unexpected(block.error());
  }

  sigset_t mask{block.value()};

  std::filesystem::path log_path{option.directorio_salida};
  log_path /= "history.log";
  std::string log_path_str{log_path.string()};

  mode_t old_mask{umask(0)};
  int fd_log = open(log_path_str.c_str(), O_WRONLY | O_CREAT | O_APPEND, log_perms);
  umask(old_mask);

  if (fd_log == -1) {
    return system_error_from_errno("No se pudo abrir el archivo de log.");
  }

  std::cout << std::format("PID (SERVER): {}\n", getpid());
  std::fflush(nullptr);

  int run_id{0};
  std::string ultimo_estado{"Ninguna ejecución todavía"};

  while (true) {
    siginfo_t info{};
    int signo = sigwaitinfo(&mask, &info);
    if (signo == -1) {
      if (errno == EINTR) {
        continue;
      }
      auto err = system_error_from_errno("Se produjo un fallo a la espera de las señales.");
      close(fd_log);
      return err;
    }

    if (info.si_signo == SIGUSR1) {
      ++run_id;

      int fd_inp = open(option.entrada.c_str(), O_RDONLY);
      if (fd_inp == -1) {
        std::cerr << std::format("[Run {}] Error al abrir la entrada: {}\n", run_id,
                                 std::system_category().message(errno));
        ultimo_estado = "Error abriendo entrada";
        continue;
      }

      std::filesystem::path out_path{option.directorio_salida};
      out_path /= std::format("run_{}.out", run_id);
      old_mask = umask(0);
      int fd_out = open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
      umask(old_mask);
      if (fd_out == -1) {
        std::cerr << std::format("[Run {}] Error al crear .out: {}\n", run_id,
                                 std::system_category().message(errno));
        close(fd_inp);
        ultimo_estado = "Error creando .out";
        continue;
      }

      std::filesystem::path err_path{option.directorio_salida};
      err_path /= std::format("run_{}.err", run_id);
      old_mask = umask(0);
      int fd_err = open(err_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
      umask(old_mask);
      if (fd_err == -1) {
        std::cerr << std::format("[Run {}] Error al crear .err: {}\n", run_id,
                                 std::system_category().message(errno));
        close(fd_inp);
        close(fd_out);
        ultimo_estado = "Error creando .err";
        continue;
      }

      std::fflush(nullptr);

      pid_t pid{fork()};
      if (pid == -1) {
        std::cerr << std::format("[Run {}] Error en fork(): {}\n", run_id,
                                 std::system_category().message(errno));
        close(fd_inp);
        close(fd_out);
        close(fd_err);
        ultimo_estado = "Error en fork()";
        continue;
      }

      if (pid == 0) {
        if (dup2(fd_inp, STDIN_FILENO) == -1 || dup2(fd_out, STDOUT_FILENO) == -1 ||
            dup2(fd_err, STDERR_FILENO) == -1) {
          _exit(125);
        }

        close(fd_err);
        close(fd_inp);
        close(fd_out);
        close(fd_log);

        sigset_t empty_set{};
        if (sigemptyset(&empty_set) == -1 ||
            sigprocmask(SIG_SETMASK, &empty_set, nullptr) == -1) {
          _exit(125);
        }

        char* argv_hijo[]{const_cast<char*>(option.comando_ruta.c_str()), nullptr};
        execv(option.comando_ruta.c_str(), argv_hijo);

        if (errno == EACCES || errno == ENOEXEC) {
          _exit(126);
        }
        _exit(127);
      }

      // Proceso padre
      close(fd_inp);
      close(fd_out);
      close(fd_err);

      int status{0};
      pid_t wait_res{-1};
      do {
        wait_res = waitpid(pid, &status, 0);
      } while (wait_res == -1 && errno == EINTR);

      if (wait_res == -1) {
        std::cerr << std::format("[Run {}] Error en waitpid(): {}\n", run_id,
                                 std::system_category().message(errno));
        ultimo_estado = "Error en waitpid()";
        continue;
      }

      if (WIFEXITED(status)) {
        ultimo_estado = std::format("código {}", WEXITSTATUS(status));
      } else if (WIFSIGNALED(status)) {
        ultimo_estado = std::format("señal {}", WTERMSIG(status));
      } else {
        ultimo_estado = "desconocido";
      }

      std::string info_log{
          std::format("Ejecución: {} | PID emisor: {} | Resultado: {}\n",
                      run_id, info.si_pid, ultimo_estado)};

      if (!write_data(fd_log, info_log)) {
        std::cerr << std::format("[Run {}] Error escribiendo en history.log: {}\n", run_id,
                                 std::system_category().message(errno));
      }

    } else if (info.si_signo == SIGUSR2) {
      std::cout << std::format("[ESTADO] PID: {} | Ejecuciones lanzadas: {} | Último resultado: {}\n",
                               getpid(), run_id, ultimo_estado);
      std::fflush(nullptr);

    } else if (info.si_signo == SIGINT || info.si_signo == SIGTERM) {
      const char* nombre_senal = (info.si_signo == SIGINT) ? "SIGINT" : "SIGTERM";
      std::cout << std::format("Señal {} recibida. Cerrando servidor limpiamente...\n", nombre_senal);
      if (close(fd_log) == -1) {
        return system_error_from_errno("Error al cerrar history.log.");
      }
      return {};
    }
  }
}

int main(int argc, char* argv[]) {
  auto arguments{get_arguments(argc, argv)};
  if (!arguments.has_value()) {
    std::string_view error;
    switch (arguments.error()) {
      case ParseErrorsArgs::unknown_option:
        error = "Opción desconocida.";
        break;
      case ParseErrorsArgs::missing_arguments:
        error = "Faltan argumentos.";
        break;
      case ParseErrorsArgs::missing_obligatory_options:
        error = "Faltan las opciones obligatorias (-d o -p).";
        break;
      case ParseErrorsArgs::multiple_mode_option:
        error = "Las opciones -d y -p son mutuamente excluyentes.";
        break;
      case ParseErrorsArgs::invalid_arguments:
        error = "Argumento inválido.";
        break;
      default:
        error = "Error desconocido.";
        break;
    }

    std::cerr << std::format("{}: {}\n", argv[0], error);
    return EXIT_FAILURE;
  }

  Options option{std::move(arguments.value())};

  if (option.modo_uso == Options::ModeTypes::CLIENT) {
    auto send_sg{send_signal(option)};
    if (!send_sg.has_value()) {
      std::cerr << std::format("{}: {}\n", argv[0], send_sg.error().what());
      return EXIT_FAILURE;
    }

    std::cout << std::format("Señal SIGUSR1 enviada correctamente al proceso {}.\n", option.pid);
    return EXIT_SUCCESS;
  }

  auto validation{validation_input(option)};
  if (!validation.has_value()) {
    std::cerr << std::format("{}: {}\n", argv[0], validation.error().what());
    return EXIT_FAILURE;
  }

  auto server{server_cliente(option)};
  if (!server.has_value()) {
    std::cerr << std::format("{}: {}\n", argv[0], server.error().what());
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
