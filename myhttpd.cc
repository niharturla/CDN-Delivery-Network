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
#include <netdb.h>
#include <unistd.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <sys/stat.h>   // <-- for fstat
#include <signal.h>
#include <fcntl.h>      // <-- for open
#include <sstream>


#include <dirent.h>     // DIR, opendir, readdir, closedir
#include <vector>       // std::vector
#include <string>       // std::string
#include <sstream>      // std::stringstream
#include <algorithm>    // std::sort
#include <limits.h>     // PATH_MAX (optional)

// Change this to your own base64(username:password)
const char* AUTH_REALM = "The_Great_Realm_of_CS252";
const char* AUTH_REQUIRED = "bmloYXIxMjM6cHVyZHVlY3MxMjMq";

int QueueLength = 5;

// Processes HTTP request
void processHTTPRequest( int socket );
const char* findAuthorizationHeader(const char*);
void sendUnauthorizedResponse(int);
void* threadWorker(void*);
void* poolWorker(void*);
int checkMode(const char*);

void sendDirectoryListing(int fd, const char* dirpath, const char* requestPath, const char* sortMode);

void sendDirectoryListing(int fd, const char* dirpath, const char* requestPath, const char* sortMode) {
    DIR* dir = opendir(dirpath);
    if (!dir) {
        const char* err =
            "HTTP/1.1 403 Forbidden\r\n"
            "Content-Type: text/html\r\n"
            "\r\n"
            "<h1>403 Forbidden</h1>";
        write(fd, err, strlen(err));
        return;
    }

    // Collect directory entries
    struct dirent* entry;
    struct stat st;
    char fullpath[4096];

    struct Item {
        std::string name;
        bool isDir;
        long size;
        long mtime;
    };

    std::vector<Item> items;

    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0) continue;

        snprintf(fullpath, sizeof(fullpath), "%s/%s", dirpath, entry->d_name);

        if (stat(fullpath, &st) < 0) continue;

        Item item;
        item.name = entry->d_name;
        item.isDir = S_ISDIR(st.st_mode);
        item.size = (long) st.st_size;
        item.mtime = (long) st.st_mtime;

        items.push_back(item);
    }

    closedir(dir);

    // Sorting
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b){
        return a.name < b.name;
    });

    if (strcmp(sortMode, "size") == 0) {
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b){
        return a.size < b.size;
    });
  }
  else if (strcmp(sortMode, "time") == 0) {
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b){
        return a.mtime < b.mtime;
    });
  }
  else { // default sort by name
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b){
        return a.name < b.name;
    });
  }


    // Build HTML response
    std::stringstream html;

    html << "<html><head><title>Index of " << requestPath
         << "</title><style>"
         << "body{font-family:Arial;} table{width:100%; border-collapse:collapse;}"
         << "th,td{padding:6px;border-bottom:1px solid #ccc;text-align:left;}"
         << "</style></head><body>";

    html << "<h2>Index of " << requestPath << "</h2>";
    html << "<p>Sort by: "
     << "<a href=\"" << requestPath << "?sort=name\">Name</a> | "
     << "<a href=\"" << requestPath << "?sort=size\">Size</a> | "
     << "<a href=\"" << requestPath << "?sort=time\">Last Modified</a>"
     << "</p>";

    html << "<table>";
    html << "<tr><th>Name</th><th>Size</th><th>Last Modified</th></tr>";

    for (auto &item : items) {
        html << "<tr>";

        // Build hyperlink relative to request path
        std::string link = requestPath;
        if (!link.empty() && link.back() != '/')
            link += "/";
        link += item.name;
        if (item.isDir) link += "/";

        html << "<td><a href=\"" << link << "\">"
             << item.name << (item.isDir ? "/" : "") << "</a></td>";

        if (item.isDir)
            html << "<td>--</td>";
        else
            html << "<td>" << item.size << "</td>";

        html << "<td>" << ctime(&item.mtime) << "</td>";
        html << "</tr>";
    }

    html << "</table></body></html>";

    std::string body = html.str();

    // Header
    char header[1024];
    int headerLen = snprintf(header, sizeof(header),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html\r\n"
        "Content-Length: %ld\r\n"
        "\r\n",
        (long) body.size()
    );

    write(fd, header, headerLen);
    write(fd, body.c_str(), body.size());
}



pthread_mutex_t accept_mutex = PTHREAD_MUTEX_INITIALIZER;


int checkMode(const char* arg) {
    if (strcmp(arg, "-f") == 0) return 1;   // fork mode
    if (strcmp(arg, "-t") == 0) return 2;   // thread per request
    if (strcmp(arg, "-p") == 0) return 3;   // thread pool
    return 0;  // not a mode: must be a port
}


void* poolWorker(void* arg) {
    int masterSocket = *(int*)arg;

    while (1) {
        struct sockaddr_in clientIPAddress;
        socklen_t alen = sizeof(clientIPAddress);

        pthread_mutex_lock(&accept_mutex); // add the mutex lock
        int slaveSocket = accept(masterSocket, 
            (struct sockaddr*)&clientIPAddress,
            &alen);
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


void* threadWorker(void* arg) {
    int fd = *(int*)arg;
    free(arg);                  // we malloc fd, so free it here
    processHTTPRequest(fd);
    close(fd);

    return NULL;                // thread exits
}


int main( int argc, char ** argv )
{
  // Print usage if not enough arguments
  if ( argc < 2 ) {
    fprintf( stderr, "%s", usage );
    exit( -1 );
  }

  int port = 8000; // default
  bool use_fork = false;
  bool use_thread = false;
  bool use_pool = false;

  if (argc == 1) {
    // no flags, no port → default iterative mode
  }
  else if (argc == 2) {
    int mode = checkMode(argv[1]);
    if (mode == 1) use_fork = true;
    else if (mode == 2) use_thread = true;
    else if (mode == 3) use_pool = true;
    else {
        port = atoi(argv[1]);  // single argument is a port
    }
  }
  else if (argc == 3) {
    int mode = checkMode(argv[1]);
    if (mode == 0) {
        fprintf(stderr, "%s", usage);
        exit(-1);
    }
    if (mode == 1) use_fork = true;
    if (mode == 2) use_thread = true;
    if (mode == 3) use_pool = true;

    port = atoi(argv[2]);
  }
  else {
    fprintf(stderr, "%s", usage);
    exit(-1);
  }

  // Validate port range
  if (port <= 1024 || port >= 65536) {
    fprintf(stderr, "Invalid port number %d\n", port);
    exit(-1);
  }

  // Set the IP address and port for this server
  struct sockaddr_in serverIPAddress; 
  memset( &serverIPAddress, 0, sizeof(serverIPAddress) );
  serverIPAddress.sin_family = AF_INET;
  serverIPAddress.sin_addr.s_addr = INADDR_ANY;
  serverIPAddress.sin_port = htons((u_short) port);
  
  // Allocate a socket
  int masterSocket =  socket(PF_INET, SOCK_STREAM, 0);
  if ( masterSocket < 0) {
    perror("socket");
    exit( -1 );
  }

  // Set socket options to reuse port.
  int optval = 1; 
  int err = setsockopt(masterSocket, SOL_SOCKET, SO_REUSEADDR, 
                       (char *) &optval, sizeof( int ) );
  if ( err < 0 ) {
    perror("setsockopt");
    // not fatal, but good to know
  }
   
  // Bind the socket to the IP address and port
  int error = bind( masterSocket,
                    (struct sockaddr *)&serverIPAddress,
                    sizeof(serverIPAddress) );
  if ( error ) {
    perror("bind");
    exit( -1 );
  }
  
  // Put socket in listening mode
  error = listen( masterSocket, QueueLength );
  if ( error ) {
    perror("listen");
    exit( -1 );
  }

  // synchronous, single-threaded server

  struct sigaction sa;
  sa.sa_handler = SIG_IGN;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_RESTART;
  sigaction(SIGCHLD, &sa, NULL);



  if (use_pool) {
    pthread_t workers[5];

    for (int i = 0; i < 5; i++) {
        pthread_create(&workers[i], NULL, poolWorker, &masterSocket);
    }

    // Main thread should wait forever so program doesn’t exit
    while (1) {
        pause();
    }
  }


  while ( 1 ) {

    // Accept incoming connections
    struct sockaddr_in clientIPAddress;
    int alen = sizeof( clientIPAddress );
    int slaveSocket = accept( masterSocket,
                              (struct sockaddr *)&clientIPAddress,
                              (socklen_t*)&alen);

    if ( slaveSocket < 0 ) {
      perror( "accept" );
      exit( -1 );
    }

    // fork each process

    if (use_fork) {
      int ret = fork();

      if (ret < 0) {
        perror(" fork "); 
        close(slaveSocket);
        continue;
      }

      if (ret == 0) {
        // in the child, it will process the http request, so what we need to do is call the process func
        close(masterSocket); // child does not accept further requests
        processHTTPRequest(slaveSocket);
        close(slaveSocket);
        exit(0);
        // clean up zombie processes

      } else {
      // parent process waits for another request
        close(slaveSocket);
        continue;
      }
    }
    // end use fork


    if (use_thread) {
      // create new thread 

      int *fdptr = (int*) malloc(sizeof(int));
      *fdptr = slaveSocket;
      pthread_t thread;

      pthread_create(&thread, NULL, threadWorker, fdptr);
      pthread_detach(thread);
      continue; // skip to next accept
    }


    // in the parent process

    processHTTPRequest(slaveSocket);
    close(slaveSocket);

  }

// end of main
}

const char* findAuthorizationHeader(const char* request) {

  const char* auth_header = strstr(request, "Authorization: Basic ");
  if (!auth_header) return NULL;

  auth_header += strlen("Authorization: Basic ");

  static char token[256];
  int i = 0;
  
  while (auth_header[i] != '\r' && auth_header[i] != '\n' && i < 255) {

    token[i] = auth_header[i];
    i++;
  }

  token[i] = '\0';
  return token;

}

void sendUnauthorizedResponse(int fd) {
    char buffer[1024];
    int len = snprintf(buffer, sizeof(buffer),
        "HTTP/1.1 401 Unauthorized\r\n"
        "WWW-Authenticate: Basic realm=\"%s\"\r\n"
        "\r\n",
        AUTH_REALM);

    write(fd, buffer, len);
}


void processHTTPRequest( int fd ) {
  // Buffer used to store the request from the client
  const int MaxRequest = 8 * 1024;
  char request[ MaxRequest + 1 ];
  int requestLength = 0;
  int n;

  // Currently character read
  unsigned char newChar;

  // check if document is a folder
  

  //
  // Read until we reach "\r\n\r\n" (end of HTTP headers)
  //
  while ( requestLength < MaxRequest &&
          ( n = read( fd, &newChar, sizeof(newChar) ) ) > 0 ) {

    request[requestLength] = newChar;
    requestLength++;

    if ( requestLength >= 4 &&
         request[requestLength-4] == '\015' &&  // \r
         request[requestLength-3] == '\012' &&  // \n
         request[requestLength-2] == '\015' &&
         request[requestLength-1] == '\012') {
      break;
    }
  }

  // Add null terminator
  request[requestLength] = 0;

  printf("REQUEST:\n%s\n", request );

  // Authentication check

  const char* clientToken = findAuthorizationHeader(request);
  //printf("%s\n", clientToken);
  printf("clientToken = %s\n", clientToken ? clientToken : "NULL");

  if (clientToken == NULL || strcmp(clientToken, AUTH_REQUIRED) != 0) {
    printf("No authetication passed");
    sendUnauthorizedResponse(fd);
    close(fd);
    return;
  }
  
  char method[16], path[1024], protocol[16];
  sscanf(request, "%s %s %s", method, path, protocol);

  // Reject any path containing ".." (directory traversal)
  if (strstr(path, "..") != NULL) {
    const char* forbidden =
        "HTTP/1.1 403 Forbidden\r\n"
        "Content-Type: text/html\r\n"
        "\r\n"
        "<h1>403 Forbidden</h1>";
    write(fd, forbidden, strlen(forbidden));
    return;
  }


  // authetication is ok
  if (strcmp(method, "GET") != 0) {
      const char* err =
            "HTTP/1.1 501 Not Implemented\r\n"
            "Content-Type: text/html\r\n"
            "\r\n"
            "<h1>501 Not Implemented</h1>";
      write(fd, err, strlen(err));
      close(fd);
      return;
  }
  // Always serve htdocs and svg

  //const char *fileName = "http-root-dir/htdocs/index.html";

  char filename[2048];

  if (strcmp(path, "/") == 0) {
    sprintf(filename, "http-root-dir/htdocs/index.html");
  } else {
    const char* p = path;

    if (p[1] && strchr(p+1, '/') == NULL) {
      printf("in htdocs");
      printf("%s", p);
      sprintf(filename, "http-root-dir/htdocs%s", p);
    } else {
      printf("in root dir");
      sprintf(filename, "http-root-dir%s", p);
    }
  }

  struct stat sb;
  if (stat(filename, &sb) < 0) {
    const char* notFound = 
      "HTTP/1.1 404 Not Found\r\n\r\n"
      "<h1>404 Not Found </h1>";
    write(fd, notFound, strlen(notFound));
    return;
  }

  // serve a directory

  char sortMode[16] = "name";   // default

  char* q = strchr(path, '?');
  if (q) {
    if (strstr(q, "sort=size"))      strcpy(sortMode, "size");
    else if (strstr(q, "sort=time")) strcpy(sortMode, "time");
    else strcpy(sortMode, "name");

    *q = '\0';  // Remove the query part from the path for directory lookup
  }


  if (S_ISDIR(sb.st_mode)) {
    sendDirectoryListing(fd, filename, path, sortMode);
    return;
  }

  // serve a open file

  int filefd = open( filename, O_RDONLY );

  if ( filefd < 0 ) {
    // Simple 404 if index.html is missing
    const char *notFoundHeader =
      "HTTP/1.1 404 Not Found\r\n"
      "Server: CS252\r\n"
      "Content-type: text/html\r\n"
      "\r\n";
    const char *notFoundBody =
      "<h1>404 Not Found</h1>\n";

    write( fd, notFoundHeader, strlen( notFoundHeader ) );
    write( fd, notFoundBody, strlen( notFoundBody ) );
    close( fd );
    return;
  }

  // Get file size
  struct stat statbuf;
  if ( fstat( filefd, &statbuf ) < 0 ) {
    perror( "fstat" );
    close( filefd );
    close( fd );
    return;
  }

  int fileSize = (int) statbuf.st_size;

  // Build and send HTTP response header
  char header[1024];
  int headerLen = snprintf( header, sizeof(header),
    "HTTP/1.1 200 OK\r\n"
    "Server: CS252\r\n"
    "Content-type: text/html\r\n"
    "Content-Length: %d\r\n"
    "\r\n",
    fileSize );

  write( fd, header, headerLen );

  // Stream file contents
  char buffer[1024];
  while ( (n = read( filefd, buffer, sizeof(buffer) )) > 0 ) {
    write( fd, buffer, n );
  }

  close( filefd );
  close( fd );
}


