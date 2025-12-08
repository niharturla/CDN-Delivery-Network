/*************************************************************
 * CS252 – Purdue University
 * myhttpd: HTTP Server with fork/thread/thread-pool + directory browsing
 *************************************************************/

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
"                                                               \n";

#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <sys/stat.h>
#include <signal.h>
#include <fcntl.h>
#include <dirent.h>
#include <limits.h>
#include <vector>
#include <string>
#include <sstream>
#include <algorithm>
#include <sys/wait.h>

//
// AUTH
//
const char* AUTH_REALM = "The_Great_Realm_of_CS252";
const char* AUTH_REQUIRED = "bmloYXIxMjM6cHVyZHVlY3MxMjMq";

time_t serverStartTime;
long totalRequests = 0;
double minServiceTime = 1e100;
double maxServiceTime = -1e100;

std::string minURL = "";
std::string maxURL = "";

pthread_mutex_t stats_mutex = PTHREAD_MUTEX_INITIALIZER;


int QueueLength = 5;

void processHTTPRequest(int fd);
void* threadWorker(void*);
void* poolWorker(void*);
void sendUnauthorizedResponse(int fd);
const char* findAuthorizationHeader(const char*);
const char* get_mime_type(const char*);
void updateStats(clock_t, const char*);
int checkMode(const char* arg);
void handleStreamPlay(int);

void handleStreamPlay(int fd) {
    // Send MJPEG header
    const char* header =
        "HTTP/1.1 200 OK\r\n"
        "Cache-Control: no-cache\r\n"
        "Connection: keep-alive\r\n"
        "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n"
        "\r\n";
    write(fd, header, strlen(header));

    // Loop through the 150 JPEG frames
    for (int i = 1; i <= 150; i++) {
        char path[256];
        sprintf(path, "http-root-dir/stream/frame%d.jpg", i);

        FILE *fp = fopen(path, "rb");
        if (!fp) continue;

        fseek(fp, 0, SEEK_END);
        long size = ftell(fp);
        fseek(fp, 0, SEEK_SET);

        unsigned char *buffer = (unsigned char*)malloc(size);
        fread(buffer, 1, size, fp);
        fclose(fp);

        // Send MJPEG frame boundary + header
        dprintf(fd,
            "--frame\r\n"
            "Content-Type: image/jpeg\r\n"
            "Content-Length: %ld\r\n"
            "\r\n",
            size
        );

        // Send JPEG data
        write(fd, buffer, size);
        write(fd, "\r\n", 2);

        free(buffer);

        // Simulate 10 FPS = 100,000 microseconds
        usleep(100000);
    }

    // End of stream
    write(fd, "--frame--\r\n", strlen("--frame--\r\n"));
}


//
// Directory Browsing Function
//


void sendDirectoryListing(
    int fd,
    const char* dirpath,
    const char* requestPath,
    const char* sortMode
);

pthread_mutex_t accept_mutex = PTHREAD_MUTEX_INITIALIZER;

int checkMode(const char* arg) {
    if (strcmp(arg, "-f") == 0) return 1;
    if (strcmp(arg, "-t") == 0) return 2;
    if (strcmp(arg, "-p") == 0) return 3;
    return 0;
}

void* poolWorker(void* arg) {
    int masterSocket = *(int*)arg;

    while (1) {
        struct sockaddr_in clientIPAddress;
        socklen_t alen = sizeof(clientIPAddress);

        pthread_mutex_lock(&accept_mutex);
        int slaveSocket =
            accept(masterSocket, (struct sockaddr*)&clientIPAddress, &alen);
        pthread_mutex_unlock(&accept_mutex);

        if (slaveSocket < 0) continue;

        processHTTPRequest(slaveSocket);
        close(slaveSocket);
    }
}

void* threadWorker(void* arg) {
    int fd = *(int*)arg;
    free(arg);
    processHTTPRequest(fd);
    close(fd);
    return NULL;
}

//
// MAIN
//
int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "%s", usage);
        exit(-1);
    }

    int port = 8000;
    bool use_fork = false, use_thread = false, use_pool = false;

    if (argc == 2) {
        int mode = checkMode(argv[1]);
        if (mode == 1) use_fork = true;
        else if (mode == 2) use_thread = true;
        else if (mode == 3) use_pool = true;
        else port = atoi(argv[1]);
    }
    else if (argc == 3) {
        int mode = checkMode(argv[1]);
        if (mode == 1) use_fork = true;
        if (mode == 2) use_thread = true;
        if (mode == 3) use_pool = true;
        port = atoi(argv[2]);
    }
    else {
        fprintf(stderr, "%s", usage);
        exit(-1);
    }

    if (port <= 1024 || port >= 65536) {
        fprintf(stderr, "Invalid port %d\n", port);
        exit(-1);
    }

    struct sockaddr_in serverIPAddress;
    memset(&serverIPAddress, 0, sizeof(serverIPAddress));
    serverIPAddress.sin_family = AF_INET;
    serverIPAddress.sin_addr.s_addr = INADDR_ANY;
    serverIPAddress.sin_port = htons((u_short)port);

    int masterSocket = socket(PF_INET, SOCK_STREAM, 0);
    if (masterSocket < 0) {
        perror("socket");
        exit(-1);
    }

    int optval = 1;
    setsockopt(masterSocket, SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(int));

    if (bind(masterSocket,
             (struct sockaddr*)&serverIPAddress,
             sizeof(serverIPAddress)) < 0) {
        perror("bind");
        exit(-1);
    }

    if (listen(masterSocket, QueueLength) < 0) {
        perror("listen");
        exit(-1);
    }

    // Clean zombies
    struct sigaction sa;
    sa.sa_handler = SIG_IGN;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGCHLD, &sa, NULL);

    if (use_pool) {
        pthread_t workers[5];
        for (int i = 0; i < 5; i++)
            pthread_create(&workers[i], NULL, poolWorker, &masterSocket);

        while (1) pause();
    }

    //
    // MAIN LOOP
    //

    serverStartTime = time(NULL);
    while (1) {
        struct sockaddr_in clientIPAddress;
        socklen_t alen = sizeof(clientIPAddress);

        int slaveSocket =
            accept(masterSocket, (struct sockaddr*)&clientIPAddress, &alen);

        if (slaveSocket < 0) continue;

        if (use_fork) {
            int pid = fork();
            if (pid == 0) {
                close(masterSocket);
                processHTTPRequest(slaveSocket);
                close(slaveSocket);
                exit(0);
            }
            close(slaveSocket);
            continue;
        }

        if (use_thread) {
            int* fdptr = (int*)malloc(sizeof(int));
            *fdptr = slaveSocket;
            pthread_t t;
            pthread_create(&t, NULL, threadWorker, fdptr);
            pthread_detach(t);
            continue;
        }

        processHTTPRequest(slaveSocket);
        close(slaveSocket);
    }

    return 0;
}

//
// FIND BASIC AUTH TOKEN
//
const char* findAuthorizationHeader(const char* req) {
    const char* p = strstr(req, "Authorization: Basic ");
    if (!p) return NULL;
    p += strlen("Authorization: Basic ");

    static char tok[256];
    int i = 0;
    while (p[i] != '\r' && p[i] != '\n' && i < 255) {
        tok[i] = p[i];
        i++;
    }
    tok[i] = '\0';
    return tok;
}

void sendUnauthorizedResponse(int fd) {
    char buf[1024];
    int len = snprintf(buf,sizeof(buf),
        "HTTP/1.1 401 Unauthorized\r\n"
        "WWW-Authenticate: Basic realm=\"%s\"\r\n\r\n",
        AUTH_REALM);
    write(fd, buf, len);
}

//
// PROCESS REQUEST
//

const char* get_mime_type(const char* path) {
    const char* ext = strrchr(path, '.');
    if (!ext) return "text/plain";

    if (strcmp(ext, ".html") == 0 || strcmp(ext, ".htm") == 0)
        return "text/html";
    if (strcmp(ext, ".gif") == 0)
        return "image/gif";
    if (strcmp(ext, ".jpg") == 0 || strcmp(ext, ".jpeg") == 0)
        return "image/jpeg";
    if (strcmp(ext, ".png") == 0)
        return "image/png";
    if (strcmp(ext, ".css") == 0)
        return "text/css";
    if (strcmp(ext, ".js") == 0)
        return "application/javascript";
    if (strstr(ext, ".svg"))
      return "image/svg+xml";


    return "application/octet-stream";
}

void updateStats(clock_t start, const char* url) {
    clock_t end = clock();
    double serviceTime = (double)(end - start) / CLOCKS_PER_SEC;

    pthread_mutex_lock(&stats_mutex);

    totalRequests++;

    if (serviceTime < minServiceTime) {
        minServiceTime = serviceTime;
        minURL = url;
    }
    if (serviceTime > maxServiceTime) {
        maxServiceTime = serviceTime;
        maxURL = url;
    }

    pthread_mutex_unlock(&stats_mutex);
}

void processHTTPRequest(int fd) {
    clock_t start = clock();
    const int Max = 8192;
    char req[Max+1];
    int len = 0;
    unsigned char c;

    char requestPathCopy[2048];
    requestPathCopy[0] = 0;

    while (len < Max && read(fd, &c, 1) > 0) {
        req[len++] = c;
        if (len >= 4 &&
            req[len-4]=='\r' && req[len-3]=='\n' &&
            req[len-2]=='\r' && req[len-1]=='\n')
            break;
    }
    req[len] = 0;

    char method[16], path[2048], proto[16];
    sscanf(req, "%s %s %s", method, path, proto);
    strcpy(requestPathCopy, path);

    // --- LOGGING ---
    struct sockaddr_in addr;
    socklen_t addrLen = sizeof(addr);
    getpeername(fd, (struct sockaddr*)&addr, &addrLen);
    char* clientIP = inet_ntoa(addr.sin_addr);

    FILE *logf = fopen("http-root-dir/logs.txt", "a");
    if (logf) {
        fprintf(logf, "%s %s\n", clientIP, path);
        fclose(logf);
    }

    // --- AUTH ---
    const char* tok = findAuthorizationHeader(req);
    if (!tok || strcmp(tok, AUTH_REQUIRED) != 0) {
        sendUnauthorizedResponse(fd);
        updateStats(start, requestPathCopy);
        return;
    }

    if (strcmp(method, "GET") != 0) {
        const char* s =
          "HTTP/1.1 501 Not Implemented\r\nContent-Type:text/html\r\n\r\n"
          "<h1>501 Not Implemented</h1>";
        write(fd, s, strlen(s));
        updateStats(start, requestPathCopy);
        return;
    }

    if (strstr(path,"..")) {
        const char* s =
          "HTTP/1.1 403 Forbidden\r\nContent-Type:text/html\r\n\r\n"
          "<h1>403 Forbidden</h1>";
        write(fd, s, strlen(s));
        updateStats(start, requestPathCopy);
        return;
    }

    // --- SORTING ---
    char cleanPath[2048];
    strcpy(cleanPath, path);

    char sortMode[16] = "name";
    char* q = strchr(cleanPath, '?');
    if (q) {
        if (strstr(q, "sort=size")) strcpy(sortMode, "size");
        else if (strstr(q, "sort=time")) strcpy(sortMode, "time");
        else strcpy(sortMode, "name");
        *q = '\0';
    }

    char filename[4096];

    if (strcmp(cleanPath, "/stream/play") == 0) {

      handleStreamPlay(fd);
      return;

    }

    // --- /logs PAGE ---
    if (strcmp(cleanPath, "/logs") == 0) {
        FILE* logread = fopen("http-root-dir/logs.txt", "r");
        if (!logread) {
            const char* msg =
              "HTTP/1.1 200 OK\r\nContent-Type:text/html\r\n\r\n"
              "<h1>No logs available</h1>";
            write(fd, msg, strlen(msg));
            updateStats(start, requestPathCopy);
            return;
        }

        std::stringstream html;
        html << "HTTP/1.1 200 OK\r\nContent-Type:text/html\r\n\r\n";
        html << "<h1>Server Logs</h1><pre>";

        char line[1024];
        while (fgets(line, sizeof(line), logread))
            html << line;

        html << "</pre>";

        fclose(logread);
        std::string out = html.str();
        write(fd, out.c_str(), out.size());
        updateStats(start, requestPathCopy);
        return;
    }

    // --- /stats PAGE ---
    if (strcmp(cleanPath, "/stats") == 0) {
        time_t now = time(NULL);
        long uptime = now - serverStartTime;

        pthread_mutex_lock(&stats_mutex);

        std::stringstream html;
        html << "HTTP/1.1 200 OK\r\nContent-Type:text/html\r\n\r\n";
        html << "<h1>Server Statistics</h1>";
        html << "<p><b>Students:</b> Nihar Turlapati</p>";
        html << "<p><b>Uptime:</b> " << uptime << " seconds</p>";
        html << "<p><b>Total Requests:</b> " << totalRequests << "</p>";
        html << "<p><b>Min Service Time:</b> " << minServiceTime
             << " sec<br>URL: " << minURL << "</p>";
        html << "<p><b>Max Service Time:</b> " << maxServiceTime
             << " sec<br>URL: " << maxURL << "</p>";

        pthread_mutex_unlock(&stats_mutex);

        std::string out = html.str();
        write(fd, out.c_str(), out.size());
        updateStats(start, requestPathCopy);
        return;
    }

    // --- CGI-BIN ---
    if (strncmp(cleanPath, "/cgi-bin/", 9) == 0) {
        char scriptPath[4096];
        sprintf(scriptPath, "http-root-dir%s", cleanPath);

        char *qs = strchr(path, '?');
        if (qs) { *qs = '\0'; qs++; }

        int pid = fork();
        if (pid < 0) {
            perror("fork");
            updateStats(start, requestPathCopy);
            return;
        }

        if (pid == 0) {
            dup2(fd, STDOUT_FILENO);
            printf("HTTP/1.1 200 OK\r\n");
            fflush(stdout);

            setenv("REQUEST_METHOD", "GET", 1);
            setenv("SCRIPT_NAME", cleanPath + 9, 1);
            setenv("QUERY_STRING", qs ? qs : "", 1);

            char* argv[2];
            argv[0] = scriptPath;
            argv[1] = NULL;

            execv(scriptPath, argv);
            perror("execv");
            exit(1);
        }

        waitpid(pid, NULL, 0);
        updateStats(start, requestPathCopy);
        return;
    }

    // --- FILE MAPPING ---


    fprintf(stderr, "cleanPath = '%s'\n", cleanPath);

    if (cleanPath[0] != '/') {
      char tmp[1024];
      snprintf(tmp, sizeof(tmp), "/%s", cleanPath);
      strcpy(cleanPath, tmp);
    }


    if (strcmp(cleanPath, "/") == 0)
        sprintf(filename, "http-root-dir/htdocs/index.html");
    else if (strncmp(cleanPath, "/icons/", 7) == 0)
        sprintf(filename, "http-root-dir%s", cleanPath);
    else
        sprintf(filename, "http-root-dir/htdocs%s", cleanPath);


    struct stat st;
    if (stat(filename, &st) < 0) {
        const char* msg =
          "HTTP/1.1 404 Not Found\r\n\r\n<h1>404 Not Found</h1>";
        write(fd, msg, strlen(msg));
        updateStats(start, requestPathCopy);
        return;
    }

    if (S_ISDIR(st.st_mode)) {
        sendDirectoryListing(fd, filename, cleanPath, sortMode);
        updateStats(start, requestPathCopy);
        return;
    }

    // --- FILE SERVING ---
    int f = open(filename, O_RDONLY);
    if (f < 0) {
        const char* msg =
          "HTTP/1.1 404 Not Found\r\n\r\n<h1>404 Not Found</h1>";
        write(fd, msg, strlen(msg));
        updateStats(start, requestPathCopy);
        return;
    }

    struct stat sb;
    fstat(f, &sb);

    const char* mime = get_mime_type(filename);

    char hdr[1024];
    int hlen = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\n"
        "Server: CS252\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %ld\r\n\r\n",
        mime, (long)sb.st_size
    );

    write(fd, hdr, hlen);

    char buf[1024];
    int n;
    while ((n = read(f, buf, sizeof(buf))) > 0)
        write(fd, buf, n);

    close(f);

    updateStats(start, requestPathCopy);
}

//
// DIRECTORY LISTING
//
void sendDirectoryListing(
    int fd,
    const char* dirpath,
    const char* requestPath,
    const char* sortMode
) {

    DIR* dir = opendir(dirpath);
    if (!dir) {
        const char* s =
          "HTTP/1.1 403 Forbidden\r\nContent-Type:text/html\r\n\r\n"
          "<h1>403 Forbidden</h1>";
        write(fd,s,strlen(s));
        return;
    }

    struct dirent* e;
    struct stat st;
    char full[4096];

    struct Item {
        std::string name;
        bool isDir;
        long size;
        long mtime;
    };

    std::vector<Item> items;

    while ((e=readdir(dir)) != NULL) {
       // if (!strcmp(e->d_name,".")) continue;
        if (!strcmp(e->d_name,".") || !strcmp(e->d_name,".."))
          continue;


        snprintf(full,sizeof(full),"%s/%s",dirpath,e->d_name);
        if (stat(full,&st)<0) continue;

        Item it;
        it.name = e->d_name;
        it.isDir = S_ISDIR(st.st_mode);
        it.size = (long)st.st_size;
        it.mtime = (long)st.st_mtime;
        items.push_back(it);
    }
    closedir(dir);

    // Sorting
    if (!strcmp(sortMode,"size")) {
        std::sort(items.begin(),items.end(),
            [](auto&a, auto&b){return a.size<b.size;});
    }
    else if (!strcmp(sortMode,"time")) {
        std::sort(items.begin(),items.end(),
            [](auto&a, auto&b){return a.mtime<b.mtime;});
    }
    else {
        std::sort(items.begin(),items.end(),
            [](auto&a, auto&b){return a.name<b.name;});
    }

    //
    // Build HTML
    //
    std::stringstream html;

    html <<
      "HTTP/1.1 200 OK\r\n"
      "Content-Type:text/html\r\n\r\n";

    html << "<html><head><title>Index of "
         << requestPath
         << "</title></head><body>\n";

    // Sorting links
    html << "<p>Sort by: "
         << "<a href=\"" << requestPath << "?sort=name\">Name</a> | "
         << "<a href=\"" << requestPath << "?sort=size\">Size</a> | "
         << "<a href=\"" << requestPath << "?sort=time\">Last Modified</a>"
         << "</p>";

    // TABLE HEADER
    html << "<table border='0' cellpadding='5'>\n";
    html << "<tr><th>Name</th><th>Size</th><th>Last Modified</th></tr>\n";

      // ---------------------
    // Build Parent Directory Link
    // ---------------------
    std::string parent = requestPath;

    // Ensure requestPath ends with '/'
    if (!parent.empty() && parent.back() != '/')
      parent += "/";

    // Remove trailing '/'
    parent = parent.substr(0, parent.size() - 1);
    
    // Find previous '/'
    size_t slash = parent.find_last_of('/');
    if (slash != std::string::npos)
      parent = parent.substr(0, slash);
    else
      parent = "/";

    // Ensure not empty
    if (parent.empty())
      parent = "/";

    html <<
"<tr>"
"<td><img src=\"/icons/back.xbm\"> "
"<a href=\"../\">Parent Directory</a></td>"
"<td>--</td><td>--</td>"
"</tr>\n";


    // Directory entries
    for (auto &it : items) {
        // Build link
        /*
        std::string link = requestPath;
        if (!link.empty() && link.back()!='/') link += "/";
        link += it.name;
        if (it.isDir) link += "/";*/


        // Always make requestPath absolute
      std::string base = requestPath;
      if (base.empty()) base = "/";
      if (base[0] != '/') base = "/" + base;

      // Ensure base ends with "/"
      if (base.back() != '/')
        base += "/";

      std::string link = base + it.name;
      if (it.isDir) link += "/";


        // Choose icon
        std::string icon;
        if (it.isDir)
            icon = "<img src=\"/icons/index.gif\">";
        else if (it.name.size()>=4 &&
                 it.name.substr(it.name.size()-4)==".gif")
            icon = "<img src=\"/icons/image.gif\">";
        else
            icon = "<img src=\"/icons/unknown.gif\">";

        // Row output
        html << "<tr>";
        html << "<td>" << icon << " "
             << "<a href=\"" << link << "\">"
             << it.name << (it.isDir?"/":"")
             << "</a></td>";

        if (it.isDir)
            html << "<td>-</td>";
        else
            html << "<td>" << it.size << "</td>";

        html << "<td>" << ctime(&it.mtime) << "</td>";
        html << "</tr>\n";
    }

    html << "</table></body></html>";

    std::string out = html.str();
    write(fd, out.c_str(), out.size());
}

