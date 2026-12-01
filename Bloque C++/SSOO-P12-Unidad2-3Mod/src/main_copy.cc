/**
 * Universidad de La Laguna
 * Escuela Superior de Ingeniería y Tecnología
 * Grado en Ingeniería Informática
 * Asignatura: Sistemas Operativos
 * Curso: 2º
 * Autor: Giuseppe Fuentes Moreno
 * Correo: alu0101644080@ull.edu.es
 * Fecha: 24/11/2026
 *
 * @file main_copy.cc
 * @brief Programa principal de la utilidad concurrente de copia de archivos.
 *
 * Bloquea las señales antes de crear hilos, procesa los argumentos y opciones de
 * compresión, valida las rutas de origen y destino, y lanza el hilo de atención
 * síncrona de SIGINT junto al hilo trabajador de copia.
 */

#include "copy.h"

int protected_main(int argc, char* argv[]) {
  // 1. Bloquear SIGPIPE desde el inicio del programa
  auto sigpipe_res = block_sigpipe();
  if (!sigpipe_res.has_value()) {
    std::cerr << std::format("{}: {}\n", argv[0], sigpipe_res.error().what());
    return EXIT_FAILURE;
  }

  // 2. Analizar opciones y argumentos de la línea de comandos
  auto arguments_result = parse_arguments(argc, argv);
  if (!arguments_result.has_value()) {
    switch (arguments_result.error()) {
      case ParseArgsError::unknown_option:
        std::cerr << std::format("{}: error: opción desconocida\n", argv[0]);
        break;
      case ParseArgsError::multiple_compression_options:
        std::cerr << std::format("{}: error: solo se admite una opción de compresión\n", argv[0]);
        break;
      case ParseArgsError::missing_arguments:
        std::cerr << std::format("{}: se deben indicar los archivos ORIGEN y DESTINO\n", argv[0]);
        break;
      case ParseArgsError::too_many_arguments:
        std::cerr << std::format("{}: error: demasiados argumentos\n", argv[0]);
        break;
    }
    print_usage(argv[0]);
    return EXIT_FAILURE;
  }

  Options options = arguments_result.value();

  // 3. Si se pidió compresión, localizar el ejecutable en PATH antes de empezar
  std::string compression_path;
  if (options.compression != Options::CompressionType::NONE) {
    std::string comando = get_compression_command(options.compression);
    auto found = find_command(comando);
    if (!found.has_value()) {
      std::cerr << std::format("{}: error: {} no está instalado\n", argv[0], comando);
      return EXIT_FAILURE;
    }
    compression_path = std::move(found.value());
  }

  // 4. Construir la ruta definitiva de destino y comprobar que no sea el mismo archivo
  std::string dest_path = make_dest_path(options.src_path, options);
  if (is_same_file(options.src_path, dest_path)) {
    std::cerr << std::format("{}: ORIGEN y DESTINO son el mismo archivo\n", argv[0]);
    return EXIT_FAILURE;
  }

  // 5. Bloquear SIGINT antes de crear ningún hilo
  auto signal_set_res = block_signals();
  if (!signal_set_res.has_value()) {
    std::cerr << std::format("{}: {}\n", argv[0], signal_set_res.error().what());
    return EXIT_FAILURE;
  }
  sigset_t signal_set = signal_set_res.value();

  // 6. Lanzar el hilo de señales y, en un ámbito interno, el hilo de copia
  std::stop_source copy_stop;
  bool copy_failed{false};

  std::jthread signal_thread(wait_for_signals, argv[0], signal_set, copy_stop);

  {
    std::jthread copy_thread(
        copy_worker, argv[0], std::cref(options), std::cref(dest_path),
        std::cref(compression_path), std::ref(copy_failed), copy_stop.get_token());
  }  // El destructor de copy_thread espera aquí a que termine la copia

  if (copy_failed) {
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
  // Al salir de protected_main(), el destructor de signal_thread pide su parada y lo espera.
}

int main(int argc, char* argv[]) {
  try {
    return protected_main(argc, argv);
  } catch (const std::system_error& e) {
    std::cerr << std::format("{}: error inesperado ({}): {}\n",
                             argv[0], e.code().value(), e.what());
  } catch (const std::exception& e) {
    std::cerr << std::format("{}: error inesperado: {}\n", argv[0], e.what());
  }
  return EXIT_FAILURE;
}