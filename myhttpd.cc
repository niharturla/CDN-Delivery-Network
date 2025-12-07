const char * usage =
"                                                               \n"
"myhttpd:                                                       \n"
"                                                               \n"
"Simple server program that shows how to use socket calls       \n"
"in the server side.                                            \n"
"                                                               \n"
"To use it in one window type:                                  \n"
"                                                               \n"
"   myhttpd <port>                                              \n"
"                                                               \n"
"Where 1024 < port < 65536.                                     \n"
"                                                               \n"
"In another window type:                                        \n"
"                                                               \n"
"   telnet <host> <port>                                        \n"
"                                                               \n"
"where <host> is the name of the machine where myhttpd          \n"
"is running. <port> is the port number you used when you run    \n"
"myhttpd.                                                       \n"
"

#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>
#include <unistd.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <cstring>
#include <stdio.h>
#include <time.h>
#include <sys/stat.h>
#include <signal.h>
#include <fcntl.h>
#include <dirent.h>
#include <ctype.h>
#include <cstddef>

//
// Authentication configuration
//
const char* AUTH_REALM = "The_Great_Realm_of_CS252";
const char* AUTH_REQUIRED = "bmloYXIxMjM6cHVyZHVlY3MxMjMq";

//
// Threading
//
pthread_mutex_t accept_mutex = PTHREAD_MUTEX_INITIALIZER;
int QueueLength = 5;

//
// Function declarations
//
void processHTTPRequest(int fd);
void sendUnauthorizedResponse(int fd);
const char* findAuthorizationHeader(const char* request);

int checkMode(const char* arg);
void* threadWorker(void* arg);
void* poolWorker(void* arg);

//
// Directory browsing helpers
//
typedef struct {
    char name[256];
    off_t size;
    time_t mtime;
    int is_dir;
} Entry;

void sendDirectoryListing(int fd, const char* dirpath, const char* requestPath);
int getSortType(const char* requestPath);

int compareByName(const void* a, const void* b);
int compareBySize(const void* a, const void* b);
int compareByTime(const void* a, const void* b);


//
// ----------------------  SORTING HELPERS  ----------------------
//

int getSortType(const char* requestPath) {
    const char* q = strstr(requestPath, "?sort=");
    if (!q) return 0;

    q += strlen("?sort=");

    if (strncmp(q, "size", 4) == 0) return 1;
    if (strncmp(q, "time", 4) == 0) return 2;

    return 0; // default sort=name
}

int compareByName(const void* a, const void* b) {
    const Entry* x = (const Entry*)a;
    const Entry* y = (const Entry*)b;
    return strcasecmp(x->name, y->name);
}

int compareBySize(const void* a, const void* b) {
    const Entry* x = (const Entry*)a;
    const Entry* y = (const Entry*)b;
    if (x->size < y->size) return -1;
    if (x->size > y->size) return 1;
    return 0;
}

int compareByTime(const void* a, const void* b) {
    const Entry* x = (const Entry*)a;
    const Entry* y = (const Entry*)b;
    if (x->mtime < y->mtime) return -1;
    if (x->mtime > y->mtime) return 1;
    return 0;
}

//
// --------------------  DIRECTORY LISTING  ----------------------
//

void sendDirectoryListing(int fd, const char* dirpath, const char* requestPath) {
    DIR* dir = opendir(dirpath);
    if (!dir) {
        const char* err = "HTTP/1.1 500 Internal Server Error\r\n\r\n";
        write(fd, err, strlen(err));
        return;
    }

    Entry entries[4096];
    int count = 0;

    struct dirent* de;
    while ((de = readdir(dir)) != NULL) {
        if (strcmp(de->d_name, ".") == 0)
            continue;

        char fullpath[2048];
        snprintf(fullpath, sizeof(fullpath), "%s/%s", dirpath, de->d_name);

        struct stat sb;
        if (stat(fullpath, &sb) < 0)
            continue;

        Entry* e = &entries[count++];
        strncpy(e->name, de->d_name, sizeof(e->name));
        e->size = sb.st_size;
        e->mtime = sb.st_mtime;
        e->is_dir = S_ISDIR(sb.st_mode);
    }

    closedir(dir);

    // Sort entries
    int sortType = getSortType(requestPath);
    if (sortType == 1) {
        qsort(entries, count, sizeof(Entry), compareBySize);
    } else if (sortType == 2) {
        qsort(entries, count, sizeof(Entry), compareByTime);
    } else {
        qsort(entries, count, sizeof(Entry), compareByName);
    }

    // Send HTML header
    char header[1024];
    int hdrLen = snprintf(header, sizeof(header),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html\r\n\r\n");

    write(fd, header, hdrLen);

    // Begin HTML
    dprintf(fd, "<html><body>\n<h1>Index of %s</h1>\n", requestPath);

    // Sorting controls
    dprintf(fd,
        "<p>Sort by: "
        "<a href=\"?sort=name\">name</a> | "
        "<a href=\"?sort=size\">size</a> | "
        "<a href=\"?sort=time\">time</a></p><hr>\n");

    // Entries
    for (int i = 0; i < count; i++) {
        Entry* e = &entries[i];

        char link[512];
        snprintf(link, sizeof(link), "%s%s", e->name, (e->is_dir ? "/" : ""));

        char timebuf[128];
        struct tm* tm = localtime(&e->mtime);
        strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", tm);

        dprintf(fd,
            "<a href=\"%s\">%s</a>  (%lld bytes)  modified %s<br>\n",
            link, link, (long long)e->size, timebuf);
    }

    dprintf(fd, "</body></html>");
}

//
// ------------------------- THREADS ------------------------------
//

void* threadWorker(void* arg) {
    int fd = *(int*)arg;
    free(arg);
    processHTTPRequest(fd);
    close(fd);
    return NULL;
}

void* poolWorker(void* arg) {
    int masterSocket = *(int*)arg;

    while (1) {
        struct sockaddr_in clientIPAddress;
        socklen_t alen = sizeof(clientIPAddress);

        pthread_mutex_lock(&accept_mutex);
        int slaveSocket = accept(masterSocket, (struct sockaddr*)&clientIPAddress, &alen);
        pthread_mutex_unlock(&accept_mutex);

        if (slaveSocket < 0) {
            perror("accept");
            continue;
        }

        processHTTPRequest(slaveSocket);
        close(slaveSocket);
    }

    return NULL;
}

//
// ---------------------- AUTHENTICATION ---------------------------
//

const char* findAuthorizationHeader(const char* request) {
    const char* auth = strstr(request, "Authorization: Basic ");
    if (!auth)
        return NULL;

    auth += strlen("Authorization: Basic ");

    static char token[256];
    int i = 0;
    while (auth[i] != '\r' && auth[i] != '\n' && i < 255) {
        token[i] = auth[i];
        i++;
    }
    token[i] = '\0';
    return token;
}

void sendUnauthorizedResponse(int fd) {
    char buffer[1024];
    int len = snprintf(buffer, sizeof(buffer),
        "HTTP/1.1 401 Unauthorized\r\n"
        "WWW-Authenticate: Basic realm=\"%s\"\r\n\r\n",
        AUTH_REALM);
    write(fd, buffer, len);
}

//
// --------------------------- MODES -------------------------------
//

int checkMode(const char* arg) {
    if (strcmp(arg, "-f") == 0) return 1;
    if (strcmp(arg, "-t") == 0) return 2;
    if (strcmp(arg, "-p") == 0) return 3;
    return 0;
}

//
// ------------------ MAIN HTTP SERVER LOOP ------------------------
//

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: myhttpd [-f|-t|-p] <port>\n");
        exit(-1);
    }

    int port = 8000;
    int mode = 0;

    if (argc == 2) {
        mode = checkMode(argv[1]);
        if (mode == 0)
            port = atoi(argv[1]);
    } else if (argc == 3) {
        mode = checkMode(argv[1]);
        port = atoi(argv[2]);
    }

    if (port <= 1024 || port >= 65536) {
        fprintf(stderr, "Invalid port %d\n", port);
        exit(-1);
    }

    int masterSocket = socket(PF_INET, SOCK_STREAM, 0);
    if (masterSocket < 0) {
        perror("socket");
        exit(-1);
    }

    int optval = 1;
    setsockopt(masterSocket, SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(int));

    struct sockaddr_in serverIPAddress;
    memset(&serverIPAddress, 0, sizeof(serverIPAddress));

    serverIPAddress.sin_family = AF_INET;
    serverIPAddress.sin_addr.s_addr = INADDR_ANY;
    serverIPAddress.sin_port = htons(port);

    if (bind(masterSocket, (struct sockaddr*)&serverIPAddress, sizeof(serverIPAddress)) < 0) {
        perror("bind");
        exit(-1);
    }

    if (listen(masterSocket, QueueLength) < 0) {
        perror("listen");
        exit(-1);
    }

    //
    // Eliminate zombies
    //
    struct sigaction sa;
    sa.sa_handler = SIG_IGN;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGCHLD, &sa, NULL);

    //
    // Thread Pool
    //
    if (mode == 3) {
        pthread_t workers[5];
        for (int i = 0; i < 5; i++)
            pthread_create(&workers[i], NULL, poolWorker, &masterSocket);

        while (1) pause();
    }

    //
    // Iterative / fork / thread-per-request
    //
    while (1) {
        struct sockaddr_in clientIPAddress;
        socklen_t alen = sizeof(clientIPAddress);

        int slaveSocket = accept(masterSocket, (struct sockaddr*)&clientIPAddress, &alen);
        if (slaveSocket < 0) {
            perror("accept");
            continue;
        }

        //
        // Fork mode
        //
        if (mode == 1) {
            int ret = fork();
            if (ret < 0) {
                perror("fork");
                close(slaveSocket);
                continue;
            }
            if (ret == 0) { // child
                close(masterSocket);
                processHTTPRequest(slaveSocket);
                close(slaveSocket);
                exit(0);
            } else { // parent
                close(slaveSocket);
                continue;
            }
        }

        //
        // Thread-per-request
        //
        if (mode == 2) {
            pthread_t t;
            int* fdPtr = (int*)malloc(sizeof(int));
            *fdPtr = slaveSocket;
            pthread_create(&t, NULL, threadWorker, fdPtr);
            pthread_detach(t);
            continue;
        }

        //
        // Iterative mode
        //
        processHTTPRequest(slaveSocket);
        close(slaveSocket);
    }

    return 0;
}

//
// -------------------- REQUEST PROCESSING ------------------------
//

void processHTTPRequest(int fd) {
    const int MaxRequest = 8 * 1024;
    char request[MaxRequest + 1];
    int requestLength = 0;
    int n;
    unsigned char c;

    //
    // Read until \r\n\r\n
    //
    while (requestLength < MaxRequest &&
           (n = read(fd, &c, 1)) > 0) {
        request[requestLength++] = c;

        if (requestLength >= 4 &&
            request[requestLength - 4] == '\r' &&
            request[requestLength - 3] == '\n' &&
            request[requestLength - 2] == '\r' &&
            request[requestLength - 1] == '\n')
            break;
    }

    request[requestLength] = '\0';

    printf("REQUEST:\n%s\n", request);

    //
    // Authentication
    //
    const char* token = findAuthorizationHeader(request);
    if (!token || strcmp(token, AUTH_REQUIRED) != 0) {
        sendUnauthorizedResponse(fd);
        return;
    }

    //
    // Parse method, path
    //
    char method[16], path[2048], protocol[16];
    sscanf(request, "%s %s %s", method, path, protocol);

    if (strcmp(method, "GET") != 0) {
        const char* err =
            "HTTP/1.1 501 Not Implemented\r\n"
            "Content-Type: text/html\r\n\r\n"
            "<h1>501 Not Implemented</h1>";
        write(fd, err, strlen(err));
        return;
    }

    //
    // Directory traversal protection
    //
    if (strstr(path, "..") != NULL) {
        const char* forbidden =
            "HTTP/1.1 403 Forbidden\r\n"
            "Content-Type: text/html\r\n\r\n"
            "<h1>403 Forbidden</h1>";
        write(fd, forbidden, strlen(forbidden));
        return;
    }

    //
    // Resolve filename according to Lab rules
    //
    char filename[4096];

    // Root path -> index.html
    if (strcmp(path, "/") == 0) {
        sprintf(filename, "http-root-dir/htdocs/index.html");
    }
    else if (strchr(path + 1, '/') == NULL) {
        // Single-level path -> serve from htdocs
        sprintf(filename, "http-root-dir/htdocs%s", path);
    }
    else {
        // Multi-level -> serve relative to root
        sprintf(filename, "http-root-dir%s", path);
    }

    //
    // Check file or directory
    //
    struct stat sb;
    if (stat(filename, &sb) < 0) {
        const char* notFound =
            "HTTP/1.1 404 Not Found\r\n\r\n"
            "<h1>404 Not Found</h1>";
        write(fd, notFound, strlen(notFound));
        return;
    }

    //
    // Directory browsing
    //
    if (S_ISDIR(sb.st_mode)) {
        sendDirectoryListing(fd, filename, path);
        return;
    }

    //
    // Serve a file
    //
    int filefd = open(filename, O_RDONLY);
    if (filefd < 0) {
        const char* notFound =
            "HTTP/1.1 404 Not Found\r\n\r\n"
            "<h1>404 Not Found</h1>";
        write(fd, notFound, strlen(notFound));
        return;
    }

    int fileSize = sb.st_size;

    char header[1024];
    int hlen = snprintf(header, sizeof(header),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html\r\n"
        "Content-Length: %d\r\n\r\n",
        fileSize);

    write(fd, header, hlen);

    char buffer[1024];
    while ((n = read(filefd, buffer, sizeof(buffer))) > 0) {
        write(fd, buffer, n);
    }

    close(filefd);
}

