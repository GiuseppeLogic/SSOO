#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <expected>
#include <fcntl.h>
#include <format>
#include <functional>
#include <iostream>
#include <stop_token>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/types.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

constexpr std::size_t kBlockSize = 131072;  // 128 KiB

enum class ParseErrorArgs {
  missing_arguments
};

struct Options {
  std::string destino_ruta;
  std::vector<std::string> origen_rutas;
};

struct Progress {
  std::string origen_ruta;
  std::uintmax_t total_bytes{0};
  std::atomic<std::uintmax_t> copied_bytes{0};
};

[[nodiscard]] std::unexpected<std::system_error> system_error_from_errno(
    const std::string& contexto) {
  return std::unexpected(std::system_error(errno, std::system_category(), contexto));
}

[[nodiscard]] std::expected<Options, ParseErrorArgs> get_arguments(int argc, char* argv[]) {
  if (argc < 3) {
    return std::unexpected(ParseErrorArgs::missing_arguments);
  }

  Options option;
  option.destino_ruta = argv[1];
  option.origen_rutas.reserve(static_cast<std::size_t>(argc - 2));
  for (int i = 2; i < argc; ++i) {
    option.origen_rutas.emplace_back(argv[i]);
  }

  return option;
}

[[nodiscard]] bool is_dir(const std::string& file_path) {
  struct stat st {};
  if (::stat(file_path.c_str(), &st) == -1) {
    return false;
  }
  return S_ISDIR(st.st_mode);
}

[[nodiscard]] bool are_same_file(const std::string& inp_path, const std::string& out_path) {
  struct stat st_inp {};
  struct stat st_out {};

  if (::stat(inp_path.c_str(), &st_inp) == -1) {
    return false;
  }
  if (::stat(out_path.c_str(), &st_out) == -1) {
    return false;
  }

  return (st_inp.st_dev == st_out.st_dev) && (st_inp.st_ino == st_out.st_ino);
}

[[nodiscard]] std::uintmax_t get_size(const std::string& file_path) {
  struct stat st {};
  if (::stat(file_path.c_str(), &st) == -1) {
    return 0;
  }
  return static_cast<std::uintmax_t>(st.st_size);
}

[[nodiscard]] std::expected<void, std::system_error> input_validation(const Options& option) {
  if (is_dir(option.destino_ruta)) {
    errno = EISDIR;
    return system_error_from_errno("La ruta destino existe y es un directorio.");
  }

  for (const std::string& origen : option.origen_rutas) {
    if (are_same_file(option.destino_ruta, origen)) {
      errno = EINVAL;
      return system_error_from_errno("La ruta destino y origen son el mismo archivo.");
    }
  }

  return {};
}

[[nodiscard]] bool read_data(int fd,
                             std::vector<std::uint8_t>& buffer,
                             std::size_t bytes_needed = kBlockSize) {
  std::size_t total_read{0};
  buffer.resize(bytes_needed);

  while (total_read < bytes_needed) {
    const ssize_t bytes_read{
        ::read(fd, buffer.data() + total_read, bytes_needed - total_read)};

    if (bytes_read == -1) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    if (bytes_read == 0) {
      break;
    }
    total_read += static_cast<std::size_t>(bytes_read);
  }

  buffer.resize(total_read);
  return true;
}

[[nodiscard]] bool write_data(int fd, const std::vector<std::uint8_t>& buffer) {
  std::size_t total_written{0};

  while (total_written < buffer.size()) {
    const ssize_t bytes_written{
        ::write(fd, buffer.data() + total_written, buffer.size() - total_written)};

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

[[nodiscard]] std::expected<bool, std::system_error> copiar_origen(Progress& file,
                                                                   std::stop_token copy_token,
                                                                   int fd_dest) {
  const int fd_ori{::open(file.origen_ruta.c_str(), O_RDONLY)};
  if (fd_ori == -1) {
    const std::error_code ec(errno, std::system_category());
    std::cerr << std::format(
        "file-concat: error al abrir '{}': {}\n", file.origen_ruta, ec.message());
    return false;
  }

  std::vector<std::uint8_t> buffer;
  buffer.reserve(kBlockSize);

  while (true) {
    if (copy_token.stop_requested()) {
      ::close(fd_ori);
      return std::unexpected(std::system_error(ECANCELED, std::system_category()));
    }

    if (!read_data(fd_ori, buffer)) {
      const std::error_code ec(errno, std::system_category());
      ::close(fd_ori);
      std::cerr << std::format(
          "file-concat: error al leer '{}': {}\n", file.origen_ruta, ec.message());
      return false;
    }

    if (buffer.empty()) {
      break;
    }

    if (!write_data(fd_dest, buffer)) {
      auto err = system_error_from_errno("No se pudo escribir en el archivo destino");
      ::close(fd_ori);
      return err;
    }

    file.copied_bytes.fetch_add(buffer.size(), std::memory_order_relaxed);
  }

  if (::close(fd_ori) == -1) {
    const std::error_code ec(errno, std::system_category());
    std::cerr << std::format(
        "file-concat: error al cerrar '{}': {}\n", file.origen_ruta, ec.message());
    return false;
  }

  return true;
}

void concat_worker(const std::string& dest_ruta,
                   std::vector<Progress>& progress,
                   bool& failed,
                   std::stop_token copy_token) {
  try {
    if (copy_token.stop_requested()) {
      failed = true;
      return;
    }

    const int fd_dest{::open(dest_ruta.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644)};
    if (fd_dest == -1) {
      const std::error_code ec(errno, std::system_category());
      std::cerr << std::format(
          "file-concat: fallo al abrir '{}': {}\n", dest_ruta, ec.message());
      failed = true;
      return;
    }

    auto cancelar_y_limpiar = [&]() {
      ::close(fd_dest);
      ::unlink(dest_ruta.c_str());
      std::cerr << std::format(
          "file-concat: operación cancelada, se ha eliminado {}\n", dest_ruta);
      failed = true;
    };

    for (auto& item : progress) {
      if (copy_token.stop_requested()) {
        cancelar_y_limpiar();
        return;
      }

      const auto res = copiar_origen(item, copy_token, fd_dest);
      if (!res.has_value()) {
        if (res.error().code().value() == ECANCELED) {
          cancelar_y_limpiar();
          return;
        }
        ::close(fd_dest);
        std::cerr << std::format("file-concat: {}\n", res.error().what());
        failed = true;
        return;
      }

      if (!res.value()) {
        failed = true;
      }
    }

    if (::close(fd_dest) == -1) {
      const std::error_code ec(errno, std::system_category());
      std::cerr << std::format(
          "file-concat: fallo al cerrar '{}': {}\n", dest_ruta, ec.message());
      failed = true;
    }
  } catch (const std::exception& e) {
    std::cerr << std::format("file-concat: error interno en hilo trabajador: {}\n", e.what());
    failed = true;
  } catch (...) {
    std::cerr << "file-concat: error desconocido en hilo trabajador\n";
    failed = true;
  }
}

[[nodiscard]] std::expected<sigset_t, std::system_error> block_signals() {
  sigset_t sig_set{};

  if (::sigemptyset(&sig_set) == -1 || ::sigaddset(&sig_set, SIGINT) == -1 ||
      ::sigaddset(&sig_set, SIGUSR1) == -1 || ::sigaddset(&sig_set, SIGTERM) == -1) {
    return system_error_from_errno("No se pudo construir la máscara de señales");
  }

  const int error = ::pthread_sigmask(SIG_BLOCK, &sig_set, nullptr);
  if (error != 0) {
    return std::unexpected(
        std::system_error(error, std::system_category(), "No se pudieron bloquear las señales"));
  }

  return sig_set;
}

void wait_for_signals(std::stop_token thread_token,
                      std::stop_source copy_source,
                      sigset_t sig_set,
                      const std::vector<Progress>& copy_progress) {
  try {
    while (!thread_token.stop_requested()) {
      const timespec timeout{.tv_sec = 0, .tv_nsec = 100'000'000};
      siginfo_t signal_info{};

      const int signal = ::sigtimedwait(&sig_set, &signal_info, &timeout);
      if (signal == -1) {
        if (errno == EAGAIN || errno == EINTR) {
          continue;
        }
        const std::error_code ec(errno, std::system_category());
        std::cerr << std::format("file-concat: fallo al esperar señales: {}\n", ec.message());
        break;
      }

      if (signal == SIGINT || signal == SIGTERM) {
        copy_source.request_stop();
      } else if (signal == SIGUSR1) {
        std::string salida;
        for (const Progress& elemento : copy_progress) {
          const std::uintmax_t procesados =
              elemento.copied_bytes.load(std::memory_order_relaxed);
          const std::uintmax_t totales = elemento.total_bytes;
          const std::uintmax_t porcentaje =
              (totales > 0) ? ((procesados * 100) / totales) : 0;
          salida += std::format("file-concat: {}: {} de {} bytes ({}%)\n",
                                elemento.origen_ruta,
                                procesados,
                                totales,
                                porcentaje);
        }
        std::cout << salida << std::flush;
      }
    }
  } catch (const std::exception& e) {
    std::cerr << std::format("file-concat: error interno en hilo de señales: {}\n", e.what());
  } catch (...) {
    std::cerr << "file-concat: error desconocido en hilo de señales\n";
  }
}

int main(int argc, char* argv[]) {
  try {
    const auto arguments = get_arguments(argc, argv);
    if (!arguments.has_value()) {
      const std::string_view prog = (argc > 0 && argv[0] != nullptr) ? argv[0] : "file-concat";
      std::cerr << std::format("Uso: {} DESTINO ORIGEN1 [ORIGEN2 ...]\n", prog);
      return EXIT_FAILURE;
    }

    const Options& option = arguments.value();

    const auto validation = input_validation(option);
    if (!validation.has_value()) {
      std::cerr << std::format("file-concat: {}\n", validation.error().what());
      return EXIT_FAILURE;
    }

    std::vector<Progress> progress(option.origen_rutas.size());
    for (int i{0}; i < progress.size();++i){
      progress[i].origen_ruta = option.origen_rutas[i];
      progress[i].total_bytes = get_size(option.origen_rutas[i]);
    }

    const auto block = block_signals();
    if (!block.has_value()) {
      std::cerr << std::format("file-concat: {}\n", block.error().what());
      return EXIT_FAILURE;
    }

    const sigset_t sig = block.value();
    std::stop_source copy_source;
    bool copy_failed{false};

    std::jthread hilo_senal(wait_for_signals, copy_source, sig, std::cref(progress));
    {
      std::jthread hilo_trabajador(concat_worker,
                                   std::cref(option.destino_ruta),
                                   std::ref(progress),
                                   std::ref(copy_failed),
                                   copy_source.get_token());
    }

    return copy_failed ? EXIT_FAILURE : EXIT_SUCCESS;
  } catch (const std::exception& e) {
    std::cerr << std::format("file-concat: error fatal no controlado: {}\n", e.what());
    return EXIT_FAILURE;
  } catch (...) {
    std::cerr << "file-concat: error fatal desconocido\n";
    return EXIT_FAILURE;
  }
}