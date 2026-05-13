// DECLARACIÓN DE LA FUNCIONALIDAD COMÚN PARA LA PARTE CLIENTE
// Y LA PARTE SERVIDORA
#ifndef _COMMON_H
#define _COMMON_H        1

// thread de servicio
void *server_thread(void *arg);

// crea un thread detached
int create_thread(void *(*func)(void *), void *arg);

// Inicializa el socket, le asigna un puerto seleccionado por el SO
// y lo prepara para aceptar conexiones. Recibe un parámetro de salida
// donde devuelve el puerto asignado.
int create_socket_srv(unsigned short *port);

// crea socket y se conecta al servidor a partir de IP y puerto en formato red
int create_socket_cln(unsigned int ip, unsigned short port);

// actualiza el sucesor del nodo local (usado por el servidor en OP_JOIN)
int ring_set_successor(unsigned int ip, unsigned short port);

// devuelve el directorio compartido del nodo local (usado por el servidor)
const char *ring_get_shared_dir(void);

#define OP_GET_PID 'P'
#define OP_JOIN 'J'
#define OP_GET_SUCC 'S'
#define OP_GET_SUCC_SUCC 'U'
#define OP_DOWNLOAD 'D'
#define OP_LOOKUP 'L'

#endif // _COMMON_H
