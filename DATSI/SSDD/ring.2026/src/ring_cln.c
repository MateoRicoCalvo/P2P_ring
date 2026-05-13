// FUNCIONALIDAD DE LA PARTE CLIENTE
#include <sys/mman.h>
#include <sys/uio.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <endian.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <pthread.h>

#include "ring.h"
#include "common.h"

static int is_initialized(void);
static int initialize(void);

static const char *g_shrd_dir = NULL;
static unsigned int g_local_ip = 0;
static unsigned short g_local_port = 0;
static unsigned int g_succ_ip = 0;
static unsigned short g_succ_port = 0;
static pthread_mutex_t g_succ_mutex = PTHREAD_MUTEX_INITIALIZER;

// ---- funciones internas exportadas para ring_srv.c ----

int ring_set_successor(unsigned int ip, unsigned short port) {
    pthread_mutex_lock(&g_succ_mutex);
    g_succ_ip = ip;
    g_succ_port = port;
    pthread_mutex_unlock(&g_succ_mutex);
    return 0;
}

const char *ring_get_shared_dir(void) {
    return g_shrd_dir;
}

// ---- API pública ----

// inicia el nodo añadiéndolo a la red P2P si ya está creada;
// los puertos e IPs deben estar en formato de red;
// debe devolver en el último parámetro el puerto reservado en formato red;
// retorna 0 si OK y -1 si error
int ring_init(const char *shrd_dir, unsigned int local_ip, unsigned int remote_ip,
              unsigned short remote_port, unsigned short *alloc_port) {
    if (initialize()) return -1;
    g_shrd_dir = shrd_dir;
    g_local_ip = local_ip;

    int srv_sock = create_socket_srv(&g_local_port);
    if (srv_sock < 0) return -1;
    if (alloc_port) *alloc_port = g_local_port;

    // por defecto el sucesor es uno mismo (anillo de un nodo)
    g_succ_ip = local_ip;
    g_succ_port = g_local_port;

    if (create_thread(server_thread, (void *)(intptr_t)srv_sock) < 0) {
        close(srv_sock);
        return -1;
    }

    if (remote_ip != 0) {
        // incorporarse a una red existente: enviar JOIN al nodo de contacto
        int s = create_socket_cln(remote_ip, remote_port);
        if (s < 0) return -1;

        char op = OP_JOIN;
        struct iovec iov[2];
        iov[0].iov_base = &op;
        iov[0].iov_len = 1;
        iov[1].iov_base = &g_local_port;  // ya en formato red
        iov[1].iov_len = sizeof(unsigned short);

        ssize_t tot = 1 + (ssize_t)sizeof(unsigned short);
        if (writev(s, iov, 2) != tot) { close(s); return -1; }

        // recibir el antiguo sucesor del nodo de contacto
        unsigned int old_succ_ip;
        unsigned short old_succ_port;
        if (recv(s, &old_succ_ip, sizeof(unsigned int), MSG_WAITALL) != sizeof(unsigned int)) {
            close(s); return -1;
        }
        if (recv(s, &old_succ_port, sizeof(unsigned short), MSG_WAITALL) != sizeof(unsigned short)) {
            close(s); return -1;
        }
        close(s);

        g_succ_ip = old_succ_ip;
        g_succ_port = old_succ_port;
    }

    return 0;
}

// función local que devuelve la IP y el puerto del nodo;
// retorna 0 si OK y -1 si error
int ring_self(unsigned int *ip, unsigned short *port) {
    if (!is_initialized()) return -1;
    if (ip) *ip = g_local_ip;
    if (port) *port = g_local_port;
    return 0;
}

// devuelve el PID del nodo remoto especificado o -1 si error
int ring_remote_pid(unsigned int remote_ip, unsigned short remote_port) {
    if (!is_initialized()) return -1;
    int s = create_socket_cln(remote_ip, remote_port);
    if (s < 0) return -1;

    char op = OP_GET_PID;
    if (send(s, &op, 1, 0) != 1) { close(s); return -1; }

    int remote_pid_net = -1;
    if (recv(s, &remote_pid_net, sizeof(int), MSG_WAITALL) != sizeof(int)) {
        close(s); return -1;
    }
    close(s);
    return (int)ntohl((uint32_t)remote_pid_net);
}

// función local que devuelve la IP y el puerto del nodo sucesor;
// retorna 0 si OK y -1 si error
int ring_successor(unsigned int *ip, unsigned short *port) {
    if (!is_initialized()) return -1;
    pthread_mutex_lock(&g_succ_mutex);
    if (ip) *ip = g_succ_ip;
    if (port) *port = g_succ_port;
    pthread_mutex_unlock(&g_succ_mutex);
    return 0;
}

// devuelve la IP y el puerto del nodo sucesor del especificado;
// retorna 0 si OK y -1 si error
int ring_remote_successor(unsigned int remote_ip, unsigned short remote_port,
                          unsigned int *suc_ip, unsigned short *suc_port) {
    if (!is_initialized()) return -1;
    int s = create_socket_cln(remote_ip, remote_port);
    if (s < 0) return -1;

    char op = OP_GET_SUCC;
    if (send(s, &op, 1, 0) != 1) { close(s); return -1; }

    unsigned int ip;
    unsigned short port;
    if (recv(s, &ip, sizeof(unsigned int), MSG_WAITALL) != sizeof(unsigned int)) {
        close(s); return -1;
    }
    if (recv(s, &port, sizeof(unsigned short), MSG_WAITALL) != sizeof(unsigned short)) {
        close(s); return -1;
    }
    close(s);
    if (suc_ip) *suc_ip = ip;
    if (suc_port) *suc_port = port;
    return 0;
}

// devuelve la IP y el puerto del nodo sucesor del sucesor del especificado;
// retorna 0 si OK y -1 si error
int ring_remote_successor_successor(unsigned int remote_ip, unsigned short remote_port,
                                    unsigned int *suc_suc_ip, unsigned short *suc_suc_port) {
    if (!is_initialized()) return -1;
    int s = create_socket_cln(remote_ip, remote_port);
    if (s < 0) return -1;

    char op = OP_GET_SUCC_SUCC;
    if (send(s, &op, 1, 0) != 1) { close(s); return -1; }

    unsigned int ip;
    unsigned short port;
    if (recv(s, &ip, sizeof(unsigned int), MSG_WAITALL) != sizeof(unsigned int)) {
        close(s); return -1;
    }
    if (recv(s, &port, sizeof(unsigned short), MSG_WAITALL) != sizeof(unsigned short)) {
        close(s); return -1;
    }
    close(s);
    if (suc_suc_ip) *suc_suc_ip = ip;
    if (suc_suc_port) *suc_suc_port = port;
    return 0;
}

// descarga el fichero del nodo especificado;
// retorna el tamaño del fichero si OK y -1 en caso de error
int ring_download(unsigned int remote_ip, unsigned short remote_port, const char *filename) {
    if (!is_initialized()) return -1;

    int s = create_socket_cln(remote_ip, remote_port);
    if (s < 0) return -1;

    // enviar: op_code + longitud_nombre + nombre  (sin copias, con writev)
    char op = OP_DOWNLOAD;
    int name_len = (int)strlen(filename);
    int name_len_net = htonl((uint32_t)name_len);

    struct iovec iov[3];
    iov[0].iov_base = &op;
    iov[0].iov_len = 1;
    iov[1].iov_base = &name_len_net;
    iov[1].iov_len = sizeof(int);
    iov[2].iov_base = (void *)filename;
    iov[2].iov_len = (size_t)name_len;

    ssize_t total = 1 + (ssize_t)sizeof(int) + name_len;
    if (writev(s, iov, 3) != total) { close(s); return -1; }

    // recibir tamaño del fichero (int64_t en orden de red)
    int64_t fs_net;
    if (recv(s, &fs_net, sizeof(int64_t), MSG_WAITALL) != sizeof(int64_t)) {
        close(s); return -1;
    }
    int64_t file_size = (int64_t)be64toh((uint64_t)fs_net);

    if (file_size < 0) { close(s); return -1; }

    // construir ruta destino
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", g_shrd_dir, filename);

    int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0666);
    if (fd < 0) { close(s); return -1; }

    if (file_size > 0) {
        // recibir el fichero directamente sobre mmap (zerocopy)
        if (ftruncate(fd, (off_t)file_size) < 0) { close(fd); close(s); return -1; }
        char *map = mmap(0, (size_t)file_size, PROT_WRITE, MAP_SHARED, fd, 0);
        if (map == MAP_FAILED) { close(fd); close(s); return -1; }
        if (recv(s, map, (size_t)file_size, MSG_WAITALL) != file_size) {
            munmap(map, (size_t)file_size);
            close(fd); close(s); return -1;
        }
        munmap(map, (size_t)file_size);
    }

    close(fd);
    close(s);
    return (int)file_size;
}

// busca el fichero en el anillo dando un número máximo de saltos y devolviendo
// la IP y el puerto del nodo que lo contiene;
// retorna 0 si OK y -1 si error
//
// Algoritmo (spec):
//   Si F está en este nodo  → resultado = este nodo
//   Si hops == 0            → resultado = error
//   Si no                   → reenviar a sucesor con hops-1
int ring_lookup(const char *filename, int hops, unsigned int *ip, unsigned short *port) {
    if (!is_initialized()) return -1;

    // comprobar si el fichero existe localmente
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", g_shrd_dir, filename);
    if (access(path, F_OK) == 0) {
        if (ip) *ip = g_local_ip;
        if (port) *port = g_local_port;
        return 0;
    }

    if (hops == 0) return -1;

    // reenviar al sucesor con hops-1
    unsigned int succ_ip;
    unsigned short succ_port;
    ring_successor(&succ_ip, &succ_port);

    int s = create_socket_cln(succ_ip, succ_port);
    if (s < 0) return -1;

    char op = OP_LOOKUP;
    int hops_net = htonl((uint32_t)(hops - 1));
    int name_len = (int)strlen(filename);
    int name_len_net = htonl((uint32_t)name_len);

    struct iovec iov[4];
    iov[0].iov_base = &op;
    iov[0].iov_len = 1;
    iov[1].iov_base = &hops_net;
    iov[1].iov_len = sizeof(int);
    iov[2].iov_base = &name_len_net;
    iov[2].iov_len = sizeof(int);
    iov[3].iov_base = (void *)filename;
    iov[3].iov_len = (size_t)name_len;

    ssize_t total = 1 + (ssize_t)sizeof(int) + (ssize_t)sizeof(int) + name_len;
    if (writev(s, iov, 4) != total) { close(s); return -1; }

    // recibir resultado: int (0=encontrado, otro=error)
    int result_net;
    if (recv(s, &result_net, sizeof(int), MSG_WAITALL) != sizeof(int)) {
        close(s); return -1;
    }
    int result = (int)ntohl((uint32_t)result_net);

    if (result == 0) {
        unsigned int found_ip;
        unsigned short found_port;
        if (recv(s, &found_ip, sizeof(unsigned int), MSG_WAITALL) != sizeof(unsigned int)) {
            close(s); return -1;
        }
        if (recv(s, &found_port, sizeof(unsigned short), MSG_WAITALL) != sizeof(unsigned short)) {
            close(s); return -1;
        }
        close(s);
        if (ip) *ip = found_ip;
        if (port) *port = found_port;
        return 0;
    }

    close(s);
    return -1;
}

// busca y descarga el fichero del nodo encontrado en el anillo que lo contiene;
// retorna el tamaño del fichero si OK y -1 en caso de error;
// ESTA FUNCIÓN YA ESTA COMPLETADA
int ring_get_file(const char *filename, int hops) {
    if (!is_initialized()) return -1;
    unsigned int ip, ip_local;
    unsigned short port, port_local;
    int res = ring_lookup(filename, hops, &ip, &port);
    ring_self(&ip_local, &port_local);
    // realiza la descarga si encontrado en un nodo que no es el local
    if ((res != -1) && ((ip != ip_local) || (port != port_local)))
        res = ring_download(ip, port, filename);
    return res;
}

// funciones auxiliares
static int initialized;

static int initialize(void) {
    return initialized ? 1 : (initialized = 1, 0);
}
static int is_initialized(void) {
    return initialized;
}
