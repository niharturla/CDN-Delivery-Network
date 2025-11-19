
const char * usage =
"                                                               \n"
"myhttpd:                                                \n"
"                                                               \n"
"Simple server program that shows how to use socket calls       \n"
"in the server side.                                            \n"
"                                                               \n"
"To use it in one window type:                                  \n"
"                                                               \n"
"   myhttpd <port>                                       \n"
"                                                               \n"
"Where 1024 < port < 65536.             \n"
"                                                               \n"
"In another window type:                                       \n"
"                                                               \n"
"   telnet <host> <port>                                        \n"
"                                                               \n"
"where <host> is the name of the machine where daytime-server  \n"
"is running. <port> is the port number you used when you run   \n"
"daytime-server.                                               \n"
"                                                               \n"
"Then type your name and return. You will get a greeting and   \n"
"the time of the day.                                          \n"
"                                                               \n";


#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

int QueueLength = 5;

// Processes time request
void processHTTPRequest( int socket );

int
main( int argc, char ** argv )
{
  // Print usage if not enough arguments
  if ( argc < 2 ) {
    fprintf( stderr, "%s", usage );
    exit( -1 );
  }
  
  // Get the port from the arguments
  int port = atoi( argv[1] );
  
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

  // Set socket options to reuse port. Otherwise we will
  // have to wait about 2 minutes before reusing the sae port number
  int optval = 1; 
  int err = setsockopt(masterSocket, SOL_SOCKET, SO_REUSEADDR, 
		       (char *) &optval, sizeof( int ) );
   
  // Bind the socket to the IP address and port
  int error = bind( masterSocket,
		    (struct sockaddr *)&serverIPAddress,
		    sizeof(serverIPAddress) );
  if ( error ) {
    perror("bind");
    exit( -1 );
  }
  
  // Put socket in listening mode and set the 
  // size of the queue of unprocessed connections
  error = listen( masterSocket, QueueLength);
  if ( error ) {
    perror("listen");
    exit( -1 );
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

    // Process request.
    processHTTPRequest( slaveSocket );

    // Close socket
    //close( slaveSocket );
  }
  
}

void
processHTTPRequest( int fd )
{
  // Buffer used to store the name received from the client
  const int MaxRequest = 8*1024;
  char request[ MaxRequest + 1 ];
  int requestLength = 0;
  int n;

  // Currently character read
  unsigned char newChar;

  // Last character read
  unsigned char lastChar = 0;

  //
  // The client should send <name><cr><lf>
  // Read the name of the client character by character until a
  // <CR><LF> is found.
  //
    
  while ( requestLength < MaxRequest &&
	  ( n = read( fd, &newChar, sizeof(newChar) ) ) > 0 ) {

    request[requestLength]=newChar;
    requestLength++;

    if ( requestLength >= 4 &&
         request[requestLength-4] == '\015' && 
         request[requestLength-3] == '\012' &&
         request[requestLength-2] == '\015' &&
         request[requestLength-1] == '\012') {
      // Discard previous <CR> from name
      break;
    }
  }

  // Add null character at the end of the string
  request[requestLength]=0;

  printf( "REQUEST%s\n", request);

  // Response
  const char *responseHeader = 
    "HTTP/1.1 200 Document follows \015\012"
    "Server: CS252 \015\012"
    "Content-type: text/html \015\012" // Replace text/html with content type
    "\015\012";

  write( fd, responseHeader, strlen( responseHeader ) );

  const char * document = "<H1>Welcome to CS252 HTTPServer!!!";

  // instead of returning constant document, return the request document
  // compute the content type 
  // FInd length of file: fstat
  // allocate a buffer of the size of the file using malloc
  // read entire file into buffer
  // write response header with correct content type to fd
  // write the document to fd
  // close fd
  // free buffer

  write( fd, document, strlen(document) );
  close(fd);
}
