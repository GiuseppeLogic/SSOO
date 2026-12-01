# Guía de Pruebas y Verificación — Utilidad Concurrente `copy`

Este documento recoge las comprobaciones necesarias para validar la compilación, funcionamiento, compresión, cancelación cooperativa mediante `SIGINT`, manejo de errores y seguridad entre hilos del programa `copy`.

## 1. Compilación estricta

Sitúate en el directorio del proyecto y compila con soporte para **C++23**, hilos POSIX y todas las advertencias activadas:

```bash
cd ~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod"
g++ -std=c++23 -Wall -Wextra -Wpedantic -pthread main_copy.cc copy.cc -o copy
```

* **Resultado esperado:** Compilación limpia sin ningún *warning* ni error.

## 2. Preparación del entorno de pruebas

Crea un directorio temporal en `/tmp` con un archivo grande de datos aleatorios ($200\text{ MiB}$) y un subdirectorio de destino. El uso de `/dev/urandom` evita compresiones instantáneas, dando margen temporal suficiente para probar la cancelación con `SIGINT`:

```bash
mkdir -p /tmp/test_copy && cd /tmp/test_copy
dd if=/dev/urandom of=origen.bin bs=1M count=200 status=progress
mkdir destino_dir
```

## 3. Pruebas funcionales y de integridad

### 3.1 Copia directa y verificación bit a bit

Comprueba que el archivo se copia íntegramente sin alteraciones:

```bash
~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy" origen.bin copia.bin
echo "Código de salida: $?"
sha256sum origen.bin copia.bin
```

* **Resultado esperado:** Código de salida `0` y ambas sumas SHA-256 exactamente iguales.

### 3.2 Destino indicado como directorio

Verifica que si `DESTINO` es un directorio existente, el archivo conserva su nombre base dentro de él:

```bash
~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy" origen.bin destino_dir
ls -lh destino_dir/origen.bin
```

* **Resultado esperado:** Se crea `destino_dir/origen.bin` con un tamaño de $200\text{ MiB}$.

### 3.3 Compresión (`-z`, `-j`, `-x`) e integridad

Valida los tres algoritmos de compresión soportados (`gzip`, `bzip2` y `xz`), la generación automática de extensiones y la integridad del flujo comprimido:

```bash
~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy" -z origen.bin destino_dir
gzip -t destino_dir/origen.bin.gz && echo "GZIP OK"

~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy" -j origen.bin destino_dir
bzip2 -t destino_dir/origen.bin.bz2 && echo "BZIP2 OK"

~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy" -x origen.bin destino_dir
xz -t destino_dir/origen.bin.xz && echo "XZ OK"
```

* **Resultado esperado:** Se crean `.gz`, `.bz2` y `.xz` dentro de `destino_dir` y los tres superan la verificación `-t`.

## 4. Pruebas de cancelación cooperativa (`SIGINT` / `Ctrl-C`)

### 4.1 Cancelación durante una copia directa

Simula la pulsación de `Ctrl-C` enviando `SIGINT` al proceso mientras copia:

```bash
~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy" origen.bin cancelada.bin &
PID=$!
sleep 0.05
kill -INT $PID
wait $PID
echo "Código de salida: $?"
ls -l cancelada.bin
```

* **Resultado esperado:**
  * Mensaje en `stderr`: `copy: copia cancelada, se ha eliminado cancelada.bin`.
  * Código de salida: `1`.
  * `ls` informa de que `cancelada.bin` no existe (eliminado mediante `unlink()`).

### 4.2 Cancelación durante compresión y control de procesos hijos

Usa `-x` (`xz`), el compresor más lento, para interrumpir el proceso en mitad de la tubería y comprobar que no quedan procesos huérfanos ni archivos corruptos:

```bash
~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy" -x origen.bin cancelada_comp &
PID=$!
sleep 0.3
kill -INT $PID
wait $PID
echo "Código de salida: $?"
ls -l cancelada_comp.xz
ps -ef | grep -E "xz|copy" | grep -v grep
```

* **Resultado esperado:**
  * Código de salida: `1`.
  * El archivo `cancelada_comp.xz` no existe.
  * `ps` no muestra ningún proceso `xz` o `copy` en ejecución ni en estado zombi.

## 5. Pruebas de casos límite y gestión de errores

### 5.1 Protección contra sobrescritura del mismo archivo

Comprueba que `is_same_file()` detecta tanto rutas idénticas como enlaces duros (*hard links*) hacia el mismo inodo antes de abrir el destino con `O_TRUNC`:

```bash
ln origen.bin enlace_duro.bin
~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy" origen.bin origen.bin
echo "Código de salida (misma ruta): $?"
~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy" origen.bin enlace_duro.bin
echo "Código de salida (enlace duro): $?"
ls -lh origen.bin
```

* **Resultado esperado:** Muestra `ORIGEN y DESTINO son el mismo archivo`, retorna `1` en ambos casos y `origen.bin` conserva sus $200\text{ MiB}$ intactos.

### 5.2 Validación de argumentos y errores del sistema

Ejecuta los siguientes casos erróneos para verificar los mensajes de diagnóstico y los códigos de retorno:

```bash
# Opciones de compresión incompatibles
~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy" -z -j origen.bin salida.bin
echo "Salida (-z -j): $?"

# Opción desconocida
~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy" -k origen.bin salida.bin
echo "Salida (-k): $?"

# Faltan argumentos
~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy" origen.bin
echo "Salida (faltan args): $?"

# Demasiados argumentos
~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy" a b c
echo "Salida (sobran args): $?"

# Archivo de origen inexistente
~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy" no_existe.bin salida.bin
echo "Salida (no existe): $?"
```

* **Resultado esperado:** Todos imprimen el error correspondiente por la salida de error estándar y terminan con código `1`.

## 6. Análisis de condiciones de carrera (ThreadSanitizer)

Para garantizar que no existen *data races* entre el hilo de atención de señales (`signal_thread`) y el hilo trabajador (`copy_thread`), compila una versión instrumentada con **ThreadSanitizer** en tu carpeta del proyecto y ejecútala sobre el entorno temporal:

```bash
g++ -std=c++23 -g -O1 -fsanitize=thread -pthread \
  ~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/main_copy.cc" \
  ~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy.cc" \
  -o ~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy_tsan"

# Prueba normal bajo TSan
~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy_tsan" -z origen.bin prueba_tsan

# Prueba de cancelación con SIGINT bajo TSan
~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy_tsan" -x origen.bin prueba_tsan_cancel &
PID=$!
sleep 0.3
kill -INT $PID
wait $PID
```

* **Resultado esperado:** Ninguna advertencia de `WARNING: ThreadSanitizer: data race` en la terminal.

## 7. Limpieza del entorno

Una vez finalizadas todas las comprobaciones, elimina el directorio temporal y el binario de diagnóstico:

```bash
rm -rf /tmp/test_copy
rm -f ~/"PrácticasSSOO/Bloque C++/SSOO-P12-Unidad2-3Mod/copy_tsan"
```