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
 * @file copy.h
 * @brief Declaraciones de las funciones para la utilidad concurrente de copia de archivos.
 *
 * Contiene los prototipos de las funciones encargadas de procesar los argumentos y
 * opciones de compresión, gestionar la señal SIGINT de forma síncrona en un hilo
 * dedicado y realizar copias directas o comprimidas con cancelación cooperativa.
 */

#ifndef SRC_COPY_H
#define SRC_COPY_H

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

/**
 * @brief Configuración extraída de los argumentos de la línea de comandos.
 */
struct Options {
  enum class CompressionType {
    NONE,
    GZIP,
    BZIP2,
    XZ
  };

  CompressionType compression = CompressionType::NONE;
  std::string src_path;
  std::string dest_path;
};

/**
 * @brief Estadísticas resultantes de una operación de copia con compresión.
 */
struct CompressionStats {
  std::uintmax_t original_size{0};
  std::uintmax_t compressed_size{0};

  /**
   * @brief Calcula el porcentaje de reducción obtenido tras comprimir.
   *
   * @return double Porcentaje comprimido (0.0 si el archivo original está vacío).
   */
  [[nodiscard]] double compression_percentage() const noexcept {
    if (original_size == 0) {
      return 0.0;
    }
    return (1.0 - (static_cast<double>(compressed_size) /
                   static_cast<double>(original_size))) *
           100.0;
  }
};

/**
 * @brief Posibles errores al analizar los argumentos de la línea de comandos.
 */
enum class ParseArgsError {
  unknown_option,
  multiple_compression_options,
  missing_arguments,
  too_many_arguments,
};

/**
 * @brief Genera un objeto std::unexpected con el código actual de errno.
 *
 * @param context Mensaje descriptivo sobre la operación que falló.
 * @return std::unexpected<std::system_error> Objeto de error listo para propagarse.
 */
std::unexpected<std::system_error> system_error_from_errno(std::string context);

/**
 * @brief Muestra por la salida de error estándar el modo de uso del programa.
 *
 * @param program_name Nombre con el que se invocó el ejecutable (argv[0]).
 */
void print_usage(std::string_view program_name);

/**
 * @brief Muestra por la salida estándar las estadísticas de compresión.
 *
 * @param stats Estructura con el tamaño original y el tamaño comprimido.
 */
void print_compression_stats(const CompressionStats& stats);

/**
 * @brief Analiza las opciones y argumentos de la línea de comandos.
 *
 * Procesa mediante getopt() las opciones mutuamente excluyentes (-z, -j, -x)
 * y recoge exactamente dos argumentos posicionales: ORIGEN y DESTINO.
 *
 * @param argc Número total de argumentos pasados al programa.
 * @param argv Array de cadenas con los argumentos de la línea de comandos.
 * @return std::expected<Options, ParseArgsError> Estructura Options válida o código de error.
 */
[[nodiscard]]
std::expected<Options, ParseArgsError> parse_arguments(int argc, char* argv[]);

/**
 * @brief Consulta el valor de una variable de entorno.
 *
 * @param name Nombre de la variable de entorno.
 * @return std::optional<std::string> Valor de la variable o std::nullopt si no existe.
 */
std::optional<std::string> get_environment_variable(const std::string& name);

/**
 * @brief Devuelve el nombre del ejecutable asociado al formato de compresión.
 *
 * @param compression Tipo de compresión seleccionado.
 * @return std::string Nombre del comando ("gzip", "bzip2", "xz" o "").
 */
std::string get_compression_command(Options::CompressionType compression);

/**
 * @brief Localiza la ruta absoluta de un comando ejecutable en PATH.
 *
 * @param command Nombre del comando a buscar.
 * @return std::optional<std::string> Ruta absoluta ejecutable o std::nullopt si no se encuentra.
 */
std::optional<std::string> find_command(std::string_view command);

/**
 * @brief Devuelve la extensión de archivo correspondiente al formato de compresión.
 *
 * @param compression Tipo de compresión seleccionado.
 * @return std::string Extensión (".gz", ".bz2", ".xz" o "").
 */
std::string get_compression_extension(Options::CompressionType compression);

/**
 * @brief Construye la ruta final del archivo de destino.
 *
 * Si DESTINO es un directorio existente, añade el nombre base del archivo de origen
 * y, a continuación, concatena la extensión correspondiente al formato de compresión.
 *
 * @param src_path Ruta del archivo de origen.
 * @param options Configuración del programa (ruta de destino base y tipo de compresión).
 * @return std::string Ruta definitiva del archivo de destino.
 */
std::string make_dest_path(std::string_view src_path, const Options& options);

/**
 * @brief Bloquea la señal SIGPIPE en el hilo principal antes de crear hilos.
 *
 * Evita que escribir en una tubería rota termine el proceso, haciendo que write()
 * retorne -1 con errno igual a EPIPE.
 *
 * @return std::expected<void, std::system_error> Vacío en éxito o error del sistema.
 */
[[nodiscard]]
std::expected<void, std::system_error> block_sigpipe();

/**
 * @brief Bloquea la señal SIGINT mediante pthread_sigmask().
 *
 * Debe llamarse antes de crear ningún hilo para que todos hereden esta máscara y
 * SIGINT pueda ser recogida de forma síncrona por el hilo dedicado.
 *
 * @return std::expected<sigset_t, std::system_error> Conjunto de señales bloqueadas o error.
 */
[[nodiscard]]
std::expected<sigset_t, std::system_error> block_signals();

/**
 * @brief Función principal del hilo dedicado a esperar y atender SIGINT síncronamente.
 *
 * Espera con sigtimedwait() en intervalos cortos para comprobar periódicamente el
 * stop_token de su propio std::jthread. Al recibir SIGINT solicita la cancelación
 * de la copia mediante copy_stop.request_stop().
 *
 * @param stop_token Token de parada del propio hilo de señales.
 * @param program_name Nombre del ejecutable para prefijar los mensajes.
 * @param signal_set Conjunto de señales bloqueadas a esperar (SIGINT).
 * @param copy_stop Fuente de parada compartida para cancelar la copia en curso.
 */
void wait_for_signals(
    std::stop_token stop_token,
    std::string_view program_name,
    sigset_t signal_set,
    std::stop_source copy_stop);

/**
 * @brief Comprueba si la ruta especificada corresponde a un directorio.
 *
 * @param path Ruta en el sistema de archivos a evaluar.
 * @return true Si la ruta existe y es un directorio.
 * @return false En caso contrario.
 */
bool is_directory(const std::string& path);

/**
 * @brief Determina si dos rutas apuntan físicamente al mismo archivo.
 *
 * @param src_path Ruta del archivo de origen.
 * @param dest_path Ruta del archivo de destino ya resuelta.
 * @return true Si ambos archivos existen y comparten dispositivo e inodo.
 * @return false Si son archivos distintos o alguno aún no existe.
 */
bool is_same_file(const std::string& src_path, const std::string& dest_path);

/**
 * @brief Lee un bloque de datos de un descriptor de archivo de forma robusta.
 *
 * @param fd Descriptor de archivo abierto en modo lectura.
 * @param buffer Vector donde se almacenarán los bytes leídos.
 * @param bytes_needed Tamaño máximo del bloque a leer (por defecto 128 KiB).
 * @return true Si la lectura finalizó sin errores (incluyendo EOF).
 * @return false Si ocurrió un error de lectura en la llamada al sistema.
 */
bool read_data(int fd, std::vector<uint8_t>& buffer, std::size_t bytes_needed = 131072);

/**
 * @brief Escribe el contenido completo de un búfer en un descriptor de archivo.
 *
 * @param fd Descriptor de archivo abierto en modo escritura.
 * @param buffer Vector constante con los datos a escribir.
 * @return true Si todos los bytes se escribieron correctamente.
 * @return false Si ocurrió un error durante la escritura.
 */
bool write_data(int fd, const std::vector<uint8_t>& buffer);

/**
 * @brief Copia el contenido de un archivo a otro con soporte de cancelación cooperativa.
 *
 * Comprueba stop_token antes de leer cada bloque de 128 KiB. Si se solicita la
 * cancelación, cierra los descriptores, elimina el archivo incompleto con unlink()
 * y retorna un error con código ECANCELED.
 *
 * @param src_path Ruta del archivo de origen.
 * @param dest_path Ruta del archivo de destino.
 * @param stop_token Token de cancelación cooperativa de la copia.
 * @param dst_perms Permisos base para crear el destino (por defecto 0644).
 * @return std::expected<void, std::system_error> Vacío en éxito o error del sistema.
 */
[[nodiscard]]
std::expected<void, std::system_error> copy_file(
    const std::string& src_path,
    const std::string& dest_path,
    std::stop_token stop_token,
    mode_t dst_perms = 0644);

/**
 * @brief Copia un archivo comprimiéndolo mediante un proceso hijo con soporte de cancelación.
 *
 * Ante una solicitud de cancelación, deja de escribir en la tubería, cierra su extremo
 * de escritura para enviar EOF al compresor, espera con waitpid() y elimina el archivo
 * de destino resultante con unlink(). Si finaliza con éxito, devuelve las estadísticas
 * de tamaño original y comprimido.
 *
 * @param src_path Ruta del archivo de origen.
 * @param dest_path Ruta del archivo de destino (con la extensión de compresión).
 * @param compression_path Ruta absoluta del ejecutable del compresor.
 * @param stop_token Token de cancelación cooperativa de la copia.
 * @param dst_perms Permisos base para crear el destino (por defecto 0644).
 * @return std::expected<CompressionStats, std::system_error> Estadísticas o error del sistema.
 */
[[nodiscard]]
std::expected<CompressionStats, std::system_error> copy_file_compressed(
    const std::string& src_path,
    const std::string& dest_path,
    const std::string& compression_path,
    std::stop_token stop_token,
    mode_t dst_perms = 0644);

/**
 * @brief Función principal del hilo encargado de realizar la copia del archivo.
 *
 * Ejecuta copy_file() o copy_file_compressed(). Si ocurre un error o se cancela
 * la operación mediante SIGINT, muestra el mensaje correspondiente y marca failed = true.
 * Si la compresión finaliza correctamente, muestra las estadísticas de tamaño y porcentaje.
 *
 * @param program_name Nombre del ejecutable para prefijar los mensajes de error.
 * @param options Configuración de la línea de comandos.
 * @param dest_path Ruta definitiva del archivo de destino.
 * @param compression_path Ruta del compresor (vacía si no hay compresión).
 * @param failed Bandera de salida que indica si la copia falló o fue cancelada.
 * @param stop_token Token de cancelación cooperativa.
 */
void copy_worker(
    std::string_view program_name,
    const Options& options,
    const std::string& dest_path,
    const std::string& compression_path,
    bool& failed,
    std::stop_token stop_token);

#endif