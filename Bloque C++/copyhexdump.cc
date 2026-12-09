// Nombre : Giuseppe Fuentes Moreno
// Compilación : g++ -std=c++23 copyhexdump.cc -o copyhexdump


#include<atomic>
#include<cerrno>
#include<csignal>
#include<ctime>
#include<charconv>
#include<cstring>
#include<cstdlib>
#include<cstdio>
#include<cstddef>
#include<cstdint>
#include<exception>
#include<expected>
#include<fcntl.h>
#include<format>
#include<functional>
#include<filesystem>
#include<iostream>
#include<optional>
#include<string>
#include<string_view>
#include<stop_token>
#include<system_error>
#include<sys/stat.h>
#include<sys/time.h>
#include<sys/wait.h>
#include<thread>
#include<vector>
#include<utility>
#include<unistd.h>

constexpr std::size_t tamano_bufer{64 * 1024};

std::expected<void,std::system_error> system_error_from_errno(std::string contexto){
    return std::unexpected(std::system_error(errno,std::system_category(),std::move(contexto)));
}

struct Options{
    std::string archivo_origen{""};
    std::string archivo_destino{""};
};


enum class ParseArgsError{
    missing_arguments,
};


std::expected<void,std::system_error> block_signals(){
    sigset_t sig;

    if (sigemptyset(&sig) == -1 || sigaddset(&sig,SIGTERM) == -1 ||  sigaddset(&sig,SIGPIPE) == -1){
        return std::unexpected(system_error_from_errno("No se pudo añadir las señales.").error());
    }

    int error{pthread_sigmask(SIG_BLOCK,&sig,nullptr)};

    if (error != 0){
        return std::unexpected(std::system_error(error,std::system_category(),"No se pudo bloquear las señales a interceptar."));
    }

    return {};
}

uintmax_t get_size(const std::string& ruta){
    struct stat st;

    if (stat(ruta.c_str(),&st) == -1){
        return 0;
    }

    return static_cast<uintmax_t>(st.st_size);
}


bool is_reg(const std::string& ruta){
    struct stat st;

    if (stat(ruta.c_str(),&st) == -1){
        return false;
    }

    return S_ISREG(st.st_mode);
}


std::expected<Options,ParseArgsError> get_arguments(int argc,char* argv[]){
    if (argc < 2){
        return std::unexpected(ParseArgsError::missing_arguments);
    }

    Options option;

    option.archivo_origen = std::string(argv[1]);
    option.archivo_destino = std::string(argv[2]);

    return option;
}

std::expected<void,std::system_error> valida_argumentos(const Options& option){
    std::string ruta_destino_hex{option.archivo_destino};

    ruta_destino_hex += ".hex";

    if (is_reg(ruta_destino_hex)){
        errno = EINVAL;
        return system_error_from_errno(std::format("Error existe el archivo destino hexadecimal. - Nombre del archivo: {} . - Tamaño del archivo : {}.",ruta_destino_hex,get_size(ruta_destino_hex)));
    }

    return {};
}   

bool read_data(int fd,std::vector<uint8_t>& buffer,std::size_t bytes_needed){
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


bool write_data(int fd,std::vector<uint8_t>& buffer){
    std::size_t total_write{0};

    while (total_write < buffer.size()){
        ssize_t bytes_written{write(fd,buffer.data() + total_write,buffer.size() - total_write)};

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

        total_write += static_cast<std::size_t>(bytes_written);
    }

    return true;
} 

std::expected<void,int> copy_file(std::string src_file, std::string dest_file,std::atomic<bool>& elf_flag,std::stop_token copy_token){
    int fd_ori{open(src_file.c_str(),O_RDONLY)};

    if(fd_ori == -1){
        std::cerr << "copyhexdump : Error en la apertura del archivo origen.";
        return std::unexpected(errno);
    }

    int fd_dest{open(dest_file.c_str(),O_WRONLY | O_CREAT | O_TRUNC,0644)};

    if(fd_dest == -1){
        std::cerr << "copyhexdump : Error en la apertura del archivo destino.";
        return std::unexpected(errno);
    }

    std::vector<uint8_t> buffer;

    while(true){
        if (copy_token.stop_requested()){
            std::cerr << "copyhexdum : Operación Cancelada";
            close(fd_dest);
            close(fd_ori);
            unlink(dest_file.c_str());
            return {};
        }

        if(!read_data(fd_ori,buffer,tamano_bufer)){
            std::cerr << "copyhexdump : Error en el proceso de lectura.";
            close(fd_dest);
            close(fd_ori);
            return std::unexpected(errno);
        }

        if (buffer.empty()){
            break;
        }

        if(buffer[0] == 127 && buffer[1] == 69 && buffer[2] == 76 && buffer[3] == 70){
            elf_flag.store(true);
        }

        if(!write_data(fd_dest,buffer)){
            std::cerr << "copyhexdump : Error en el proceso de escritura.";
            close(fd_dest);
            close(fd_ori);
            return std::unexpected(errno);
        }
    }

    if (close(fd_dest) == -1 || close(fd_ori) == -1){
        std::cerr << "copyhexdump : Error en la clausura de los archivos.";
        return std::unexpected(errno);
    }

    return {};
}


void copy_hexdump(std::string src_path, std::string dest_path,std::atomic<bool>& elf_flag,int& copy_error,std::stop_token copy_token){
    try
    {
        if (copy_token.stop_requested()){
            std::cerr << "copyhexdum : Operación Cancelada";
            return;
        }

        copy_error = 0;

        auto copy_result{copy_file(src_path,dest_path,elf_flag,copy_token)};
        if (!copy_result.has_value()){
            copy_error = copy_result.error();
            return;
        }

        if(elf_flag.load() == true){
            std::cout << "copyhexdump : Se detecto un archivo con cabecera ELF.";
        }
    }
    catch(const std::exception& e){
        std::cerr << std::format("copyhexdump : Error interno en el hilo de copia. - {}",e.what());
        return;
    }
    
}

void wait_for_signals(std::stop_token stop_token,const std::atomic<bool>& elf_flag,std::stop_source copy_stop){
    try{
        while(!stop_token.stop_requested()){
            siginfo_t info{};
            timespec time{.tv_sec = 0, .tv_nsec = 100'000'000};

            sigset_t sig;
            if (sigemptyset(&sig) == -1 || sigaddset(&sig,SIGTERM) == -1){
                std::cerr << "copyhexdump : Error al añadir la señal al conjunto.";
                return;
            }
            int signal{sigtimedwait(&sig,&info,&time)};

            if (signal == -1){
                std::cerr << "copyhexdump : Error en la espera de señales.";
                copy_stop.request_stop();
                return;
            }

            if(signal == SIGTERM && elf_flag.load() == false){
                copy_stop.request_stop();
            }
        }
    }
    catch(const std::exception& e)
    {
        std::cerr << std::format("copyhexdump : Error interno en el hilo de señales - {}",e.what());
        return;
    }
    
}




int main(int argc,char* argv[]){

    try
    {
         auto block{block_signals()};
        if (!block.has_value()){
            std::cerr << std::format("copyhexdump : {}", block.error().what());
            return EXIT_FAILURE;
        }

        auto argumentos{get_arguments(argc,argv)};
        if (!argumentos.has_value()){
            std::string error;
            switch (argumentos.error())
            {
            case  ParseArgsError::missing_arguments:
                error = "Faltan argumentos.";
                break;
            default:
                error = "Opción desconocida.";
                break;
            }
            std::cerr << std::format("copyhexdump : {}", error);
            return EXIT_FAILURE;
        }

        Options option{argumentos.value()};

        auto validar{valida_argumentos(option)};
        if (!validar.has_value()){
            std::cerr << std::format("copyhexdump : {}", validar.error().what());
            return EXIT_FAILURE;
        }

        std::atomic<bool> elf_flag{false};
        int copy_error{0}; 
        std::stop_source stop_source;
        std::stop_token stop_token{stop_source.get_token()};


        std::jthread hilo_senal(wait_for_signals,std::cref(elf_flag),stop_source);

        {
            std::jthread hilo_copia(copy_hexdump,option.archivo_origen,option.archivo_destino,std::ref(elf_flag),std::ref(copy_error),stop_token);
        }

        return EXIT_SUCCESS;
    }
    catch(const std::exception& e)
    {
        std::cerr << std::format("copyhexdump : Error interno en el hilo principal - {}",e.what());
        return EXIT_FAILURE;
    }

}



