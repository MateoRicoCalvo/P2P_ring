// FUNCIONALIDAD DE LA PARTE SERVIDORA
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <limits.h>
#include <endian.h>
#include <sys/stat.h>
#include <sys/sendfile.h>
#include <sys/uio.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <pthread.h>

#include "ring.h"
#include "common.h"

// thread que atiende una única petición por conexión
static void *client_handler(void *arg) {
    int s = (int)(intptr_t)arg;
    char op;

    if (recv(s, &op, 1, MSG_WAITALL) != 1) {
        close(s);
        return NULL;
    }

    switch (op) {

        // ---- Fase 1: devuelve el PID del proceso ----
        case OP_GET_PID: {
            int pid = htonl((uint32_t)getpid());
            send(s, &pid, sizeof(int), 0);
            break;
        }

        // ---- Fase 2 paso 1: alta de un nuevo nodo en el anillo ----
        // Recibe: puerto del nuevo nodo (network order, 2 bytes)
        // Envía:  IP + puerto del antiguo sucesor (6 bytes)
        case OP_JOIN: {
            unsigned short new_port;
            if (recv(s, &new_port, sizeof(unsigned short), MSG_WAITALL) != sizeof(unsigned short))
                break;

            // obtener la IP del nuevo nodo desde la conexión TCP
            struct sockaddr_in peer;
            socklen_t peer_len = sizeof(peer);
            if (getpeername(s, (struct sockaddr *)&peer, &peer_len) < 0)
                break;
            unsigned int new_ip = peer.sin_addr.s_addr;

            // leer sucesor actual antes de cambiarlo
            unsigned int old_succ_ip;
            unsigned short old_succ_port;
            ring_successor(&old_succ_ip, &old_succ_port);

            // el nuevo nodo pasa a ser el sucesor
            ring_set_successor(new_ip, new_port);

            // enviar el antiguo sucesor al nuevo nodo (será su sucesor)
            struct iovec iov[2];
            iov[0].iov_base = &old_succ_ip;
            iov[0].iov_len  = sizeof(unsigned int);
            iov[1].iov_base = &old_succ_port;
            iov[1].iov_len  = sizeof(unsigned short);
            writev(s, iov, 2);
            break;
        }

        // ---- Fase 2 paso 2: sucesor del nodo especificado ----
        // Envía: IP + puerto del sucesor local
        case OP_GET_SUCC: {
            unsigned int succ_ip;
            unsigned short succ_port;
            ring_successor(&succ_ip, &succ_port);

            struct iovec iov[2];
            iov[0].iov_base = &succ_ip;
            iov[0].iov_len  = sizeof(unsigned int);
            iov[1].iov_base = &succ_port;
            iov[1].iov_len  = sizeof(unsigned short);
            writev(s, iov, 2);
            break;
        }

        // ---- Fase 2 paso 3: sucesor del sucesor ----
        // El servidor actúa de cliente y pregunta al sucesor por SU sucesor
        case OP_GET_SUCC_SUCC: {
            unsigned int succ_ip;
            unsigned short succ_port;
            ring_successor(&succ_ip, &succ_port);

            unsigned int suc_suc_ip;
            unsigned short suc_suc_port;
            if (ring_remote_successor(succ_ip, succ_port, &suc_suc_ip, &suc_suc_port) < 0)
                break;

            struct iovec iov[2];
            iov[0].iov_base = &suc_suc_ip;
            iov[0].iov_len  = sizeof(unsigned int);
            iov[1].iov_base = &suc_suc_port;
            iov[1].iov_len  = sizeof(unsigned short);
            writev(s, iov, 2);
            break;
        }

        // ---- Fase 3: descarga directa de un fichero ----
        // Recibe: longitud_nombre (int, 4B) + nombre
        // Envía:  tamaño_fichero (int64_t, 8B) + contenido (sendfile)
        case OP_DOWNLOAD: {
            int name_len_net;
            if (recv(s, &name_len_net, sizeof(int), MSG_WAITALL) != sizeof(int))
                break;
            int name_len = (int)ntohl((uint32_t)name_len_net);
            if (name_len <= 0) break;

            char *filename = malloc((size_t)name_len + 1);
            if (!filename) break;
            if (recv(s, filename, (size_t)name_len, MSG_WAITALL) != name_len) {
                free(filename); break;
            }
            filename[name_len] = '\0';

            // construir ruta completa al fichero
            char path[PATH_MAX];
            snprintf(path, sizeof(path), "%s/%s", ring_get_shared_dir(), filename);
            free(filename);

            int fd = open(path, O_RDONLY);
            if (fd < 0) {
                // fichero no encontrado → tamaño = -1
                int64_t fs_err = (int64_t)htobe64((uint64_t)(-1LL));
                send(s, &fs_err, sizeof(int64_t), 0);
                break;
            }

            struct stat st;
            if (fstat(fd, &st) < 0) {
                close(fd);
                int64_t fs_err = (int64_t)htobe64((uint64_t)(-1LL));
                send(s, &fs_err, sizeof(int64_t), 0);
                break;
            }

            off_t file_size = st.st_size;
            int64_t fs_net = (int64_t)htobe64((uint64_t)file_size);

            if (file_size > 0) {
                // enviar tamaño con MSG_MORE para que kernel agrupe con el contenido
                send(s, &fs_net, sizeof(int64_t), MSG_MORE);
                sendfile(s, fd, NULL, (size_t)file_size);
            } else {
                send(s, &fs_net, sizeof(int64_t), 0);
            }
            close(fd);
            break;
        }

        // ---- Fase 4: búsqueda de fichero en el anillo ----
        // Recibe: hops (int, 4B) + longitud_nombre (int, 4B) + nombre
        // Envía:  resultado (int, 4B) + [IP (4B) + puerto (2B) si encontrado]
        //
        // La "recursividad de red" se implementa llamando a ring_lookup,
        // que comprueba localmente y reenvía al sucesor si hace falta.
        case OP_LOOKUP: {
            int hops_net;
            if (recv(s, &hops_net, sizeof(int), MSG_WAITALL) != sizeof(int))
                break;
            int hops = (int)ntohl((uint32_t)hops_net);

            int name_len_net;
            if (recv(s, &name_len_net, sizeof(int), MSG_WAITALL) != sizeof(int))
                break;
            int name_len = (int)ntohl((uint32_t)name_len_net);
            if (name_len <= 0) break;

            char *filename = malloc((size_t)name_len + 1);
            if (!filename) break;
            if (recv(s, filename, (size_t)name_len, MSG_WAITALL) != name_len) {
                free(filename); break;
            }
            filename[name_len] = '\0';

            unsigned int found_ip;
            unsigned short found_port;
            int res = ring_lookup(filename, hops, &found_ip, &found_port);
            free(filename);

            if (res == 0) {
                int res_net = htonl(0);
                struct iovec iov[3];
                iov[0].iov_base = &res_net;
                iov[0].iov_len  = sizeof(int);
                iov[1].iov_base = &found_ip;
                iov[1].iov_len  = sizeof(unsigned int);
                iov[2].iov_base = &found_port;
                iov[2].iov_len  = sizeof(unsigned short);
                writev(s, iov, 3);
            } else {
                int res_net = htonl((uint32_t)(-1));
                send(s, &res_net, sizeof(int), 0);
            }
            break;
        }

        default:
            fprintf(stderr, "operacion desconocida: %c\n", op);
            break;
    }

    close(s);
    return NULL;
}

// función para el thread que implementa la funcionalidad de servidor;
// debe recibir como argumento el socket de servicio
void *server_thread(void *arg) {
    int srv_sock = (int)(intptr_t)arg;
    while (1) {
        int s = accept(srv_sock, NULL, NULL);
        if (s < 0) {
            perror("error en accept");
            continue;
        }
        create_thread(client_handler, (void *)(intptr_t)s);
    }
    return NULL;
}
