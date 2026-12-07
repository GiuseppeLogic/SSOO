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
  std::string destino;
  std::vector<std::string> origenes;
};

struct FileProgress{
  std::string origen;
  uintmax_t total_bytes;
  std::atomic<uintmax_t> bytes_copiados{0};
};


std::expected<void,std::system_error> system_error_from_errno(std::string contexto){
  return std::unexpected(std::system_error(errno,std::system_category(),std::move(contexto)));
}

enum class ParseErrorArgs{
  missing_arguments
};

bool is_dir(const std::string& file_path) {
  struct stat st {};
  if (::stat(file_path.c_str(), &st) == -1) {
    return false;
  }
  return S_ISDIR(st.st_mode);
}

bool are_same_file(const std::string& inp_path, const std::string& out_path) {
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

std::uintmax_t get_size(const std::string& file_path) {
  struct stat st {};
  if (::stat(file_path.c_str(), &st) == -1) {
    return 0;
  }
  return static_cast<std::uintmax_t>(st.st_size);
}

std::expected<Options,ParseErrorArgs> get_arguments(int argc, char* argv[]){
  if (argc < 3){
    return std::unexpected(ParseErrorArgs::missing_arguments);
  }

  Options option;
  int indopt = 1;
  option.destino = std::string(argv[indopt]);
  ++indopt;
  for (int i = indopt; i < argc; ++i){
    option.origenes.emplace_back(std::string(argv[i]));
  }

  return option;
}

std::expected<void,std::system_error> validate_input(const Options& option){
  std::string destino{option.destino};

  if (is_dir(destino)){
    errno = EINVAL;
    return system_error_from_errno("La ruta destino existe y es un directorio.");
  }

  for(auto& origen : option.origenes){
    if (are_same_file(destino,origen)){
      errno = EINVAL;
      return system_error_from_errno("El archivo destino coincide con alguno de los origen.");
    }
  }

  return {};
}

bool read_data(int fd,
                             std::vector<std::uint8_t>& buffer,
                             std::size_t bytes_needed = 131072) {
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

bool write_data(int fd, const std::vector<std::uint8_t>& buffer) {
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

std::expected<bool,std::system_error> copy_replace(std::stop_token copy_token, FileProgress& file,int fd,std::atomic<bool>& paused){

  int fd_ori{open(file.origen.c_str(),O_RDONLY)};
  if (fd_ori == -1){
    std::cerr << "bytereplace : Error al abrir el archivo origen\n.";
    return false;
  }

  std::vector<uint8_t> buffer;

  while(true){
    if (copy_token.stop_requested()){
      close(fd_ori);
      return std::unexpected(std::system_error(ECANCELED,std::system_category()));
    }

    if (paused.load() == true){
      paused.wait(true);
    }

    if (copy_token.stop_requested()){
      close(fd_ori);
      return std::unexpected(std::system_error(ECANCELED,std::system_category()));
    }

    if (!read_data(fd_ori,buffer)){
      close(fd_ori);
      std::cerr << "bytereplace : Error al leer el archivo origen\n.";
      return false;
    }

    if (buffer.empty()){
      break;
    }

    for(auto& byte : buffer){
      if (byte == 0){
        byte = 32;
      }
    }

    if(!write_data(fd,buffer)){
      close(fd_ori);
      return std::unexpected(system_error_from_errno("Error al escribir en el archivo destino.").error());
    }

    file.bytes_copiados += buffer.size();
  }

  if (close(fd_ori) == -1){
    std::cerr << "bytereplace : Error al leer el archivo origen\n.";
    return false;
  }

  return true;
}

void hilo_trabajador(const std::string& destino,bool& failed,std::vector<FileProgress>& progress,std::atomic<bool>& paused,std::stop_token copy_token){
  try{
    if (copy_token.stop_requested()){
      failed = true;
      return;
    }

    if (paused.load() == true){
      paused.wait(true);
    }

    if (copy_token.stop_requested()){
      failed = true;
      return;
    }

    int fd_dest{open(destino.c_str(),O_WRONLY | O_CREAT | O_TRUNC,0644)};
    if (fd_dest == -1){
      std::cerr << "bytereplace : Error al abrir el archivo destino.";
      failed = true;
      return;
    }

    for (auto& origen_progress : progress){
      if (copy_token.stop_requested()){
        std::cerr << "bytereplace : Operación cancelada.";
        close(fd_dest);
        unlink(destino.c_str());
        failed = true;
        return;
      }

      if (paused.load() == true){
        paused.wait(true);
      }

      if (copy_token.stop_requested()){
        std::cerr << "bytereplace : Operación cancelada.";
        close(fd_dest);
        unlink(destino.c_str());
        failed = true;
        return;
      }

      auto resultado = copy_replace(copy_token,origen_progress,fd_dest,paused);
      if (!resultado.has_value()){
        if(resultado.error().code().value() == ECANCELED){
          std::cerr << "bytereplace : Operación cancelada.";
          close(fd_dest);
          unlink(destino.c_str());
          failed = true;
          return;
        }

        std::cerr << std::format("bytereplace : {}",resultado.error().what());
        close(fd_dest);
        failed = true;
        return;
      }

      if (!resultado.value()){
        failed = true;
      }
    }

    if(close(fd_dest) == -1){
      std::cerr << std::format("bytereplace : Error al cerrar el archivo de entrada.\n");
      failed = true;
      return;
    }
  }
  catch(const std::exception& e){
    std::cerr << std::format("bytereplace : Error interno en el hilo de trabajo. - {}", e.what()) << '\n';
    failed = true;
  }catch(...){
    std::cerr << "bytereplace : Error desconocido en el hilo de trabajo.\n";
    failed = true;
  }
}

std::expected<sigset_t, std::system_error> block_signals(){
  sigset_t sig_set{};

  if (::sigemptyset(&sig_set) == -1 || ::sigaddset(&sig_set, SIGINT) == -1 ||
      ::sigaddset(&sig_set, SIGUSR1) == -1 || ::sigaddset(&sig_set, SIGTERM) == -1 || ::sigaddset(&sig_set, SIGUSR2) == -1) {
    return std::unexpected(system_error_from_errno("No se pudo construir la máscara de señales").error());
  }

  const int error = ::pthread_sigmask(SIG_BLOCK, &sig_set, nullptr);
  if (error != 0) {
    return std::unexpected(
        std::system_error(error, std::system_category(), "No se pudieron bloquear las señales"));
  }

  return sig_set;
}

void waiting_for_signals(std::stop_token copy_token, std::stop_source copy_source, std::atomic<bool>& paused,sigset_t& sig,const std::vector<FileProgress>& progress){
  try{
    while(!copy_token.stop_requested()){
      siginfo_t info{};
      timespec time{.tv_sec = 0, .tv_nsec = 100'000'000};

      int signal = sigtimedwait(&sig,&info,&time);
      if (signal == -1){
        if (errno == EAGAIN || errno == EINTR){
          continue;
        }
        std::cerr << "bytereplace : Error en la espera de la señal.\n";
        return;
      }

      if (signal == SIGINT || signal == SIGTERM){
        copy_source.request_stop();
        paused.store(false);
        paused.notify_all();
      }else if(signal == SIGUSR2){
       if (paused.load()) {
          paused.store(false);
          paused.notify_all();
          std::cout << "byte-replace: ejecución reanudada\n" << std::flush;
        } else {
          paused.store(true);
          std::cout << "byte-replace: ejecución pausada\n" << std::flush;
        }
      }else if(signal == SIGUSR1){
        std::string salida;
        for (const FileProgress& origen : progress ) {
          const std::uintmax_t procesados =
              origen.bytes_copiados.load(std::memory_order_relaxed);
          const std::uintmax_t totales = origen.total_bytes;
          const std::uintmax_t porcentaje =
              (totales > 0) ? ((procesados * 100) / totales) : 0;
          const std::string_view estado = paused.load() ? "PAUSADO" : "ACTIVO";
          salida += std::format("byte-replace [{}]: {}: {} de {} bytes ({}%)\n",
                                estado,
                                origen.origen,
                                procesados,
                                totales,
                                porcentaje);
        }
        std::cout << salida << std::flush;
      }
    }
  }catch(const std::exception& e){
    std::cerr << std::format("bytereplace : Error interno en el hilo de señales. - {}", e.what()) << '\n';
  }catch(...){
    std::cerr << "bytereplace : Error desconocido en el hilo de señales.\n";
  }
}

int main(int argc, char* argv[]){
  try{
    const auto arguments = get_arguments(argc, argv);
    if (!arguments.has_value()) {
      const std::string_view prog = (argc > 0 && argv[0] != nullptr) ? argv[0] : "bytereplace";
      std::cerr << std::format("Uso: {} DESTINO ORIGEN1 [ORIGEN2 ...]\n", prog);
      return EXIT_FAILURE;
    }

    const Options& option = arguments.value();

    const auto validation = validate_input(option);
    if (!validation.has_value()) {
      std::cerr << std::format("bytereplace: {}\n", validation.error().what());
      return EXIT_FAILURE;
    }

    std::vector<FileProgress> progress(option.origenes.size());
    for (std::size_t i = 0; i < option.origenes.size(); ++i) {
      progress[i].origen = option.origenes[i];
      progress[i].total_bytes = get_size(option.origenes[i]);
    }

    const auto block = block_signals();
    if (!block.has_value()) {
      std::cerr << std::format("bytereplace: {}\n", block.error().what());
      return EXIT_FAILURE;
    }

    sigset_t sig = block.value();
    std::stop_source copy_source;
    std::atomic<bool> paused{false};
    bool failed{false};


    std::jthread hilo_senal(waiting_for_signals,copy_source,std::ref(paused),std::ref(sig),std::cref(progress));

    {
      std::jthread hilo_copia(hilo_trabajador,
                        std::cref(option.destino),
                        std::ref(failed),
                        std::ref(progress),
                        std::ref(paused),
                        copy_source.get_token());
    }

    if (failed){
      return EXIT_FAILURE; 
    }

    return EXIT_SUCCESS;

  }catch(const std::exception& e){
    std::cerr << std::format("bytereplace : Error interno del hilo principal. - {}\n",e.what());
    return EXIT_FAILURE;
  }catch(...){
    std::cerr << std::format("bytereplace : Error desconocido del hilo de señales.\n");
    return EXIT_FAILURE;
  }
}