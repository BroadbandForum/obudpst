/*
 * Copyright (c) 2020, Broadband Forum
 * Copyright (c) 2020, AT&T Communications
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * 3. Neither the name of the copyright holder nor the names of its
 *    contributors may be used to endorse or promote products derived from this
 *    software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 *
 *
 * UDP Speed Test - udpst.c
 *
 * This file contains main() and handles configuration initialization as well
 * as parameter processing.
 *
 * Author                  Date          Comments
 * --------------------    ----------    ----------------------------------
 * Len Ciavattone          01/16/2019    Created
 * Len Ciavattone          10/18/2019    Add param for load sample period
 * Len Ciavattone          11/04/2019    Add minimum delays to summary
 * Len Ciavattone          06/16/2020    Add dual-stack (IPv6) support
 * Len Ciavattone          07/02/2020    Added (HMAC-SHA256) authentication
 * Len Ciavattone          08/04/2020    Rearranged source files
 * Len Ciavattone          09/03/2020    Added __linux__ conditionals
 * Len Ciavattone          10/09/2020    Add parameter for bimodal support
 * Len Ciavattone          11/10/2020    Add option to ignore OoO/Dup
 * Len Ciavattone          06/08/2021    Add DISABLE_INT_TIMER conditional
 *                                       to support older client devices
 * Len Ciavattone          10/13/2021    Refresh with clang-format
 *                                       Limit format options to client
 *                                       Add TR-181 fields in JSON
 *                                       Add JSON error status and message
 * Len Ciavattone          11/18/2021    Add backward compat. protocol version
 *                                       Add bandwidth management support
 * Len Ciavattone          12/08/2021    Add starting sending rate
 * Len Ciavattone          12/17/2021    Add payload randomization
 * Len Ciavattone          12/21/2021    Add traditional (1500 byte) MTU
 * Len Ciavattone          02/02/2022    Add rate adj. algo. selection
 * Len Ciavattone          12/29/2022    Add single test option on server
 * Len Ciavattone          01/14/2023    Add multi-connection support
 * Len Ciavattone          02/14/2023    Add per-server port selection and
 *                                       clock updates based on rx packets
 * Len Ciavattone          03/04/2023    Load balance returned epoll events
 * Len Ciavattone          03/22/2023    Add optimization output to banner
 * Len Ciavattone          04/04/2023    Add optional rate limiting to banner
 * Len Ciavattone          05/24/2023    Add data output (export) capability
 * Len Ciavattone          10/01/2023    Updated ErrorStatus values
 * Len Ciavattone          03/03/2024    Add multi-key support
 * Len Ciavattone          04/12/2024    Add checksum info to banner
 * Len Ciavattone          09/15/2025    Add RFC compatibility, performance
 *                                       statistics, and improved idling
 * Len Ciavattone          10/30/2025    Add export all as optional
 * Len Ciavattone          12/12/2025    Add sending rate adj. suppression
 * Len Ciavattone          04/19/2026    Add ECN CE support
 * Len Ciavattone          08/21/2026    Add client interface binding
 * Len Ciavattone          11/21/2026    Allow legacy sub-interval and
 *                                       traffic rate in alt. direction
 *
 */

#define UDPST
#ifdef __linux__
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <sys/epoll.h>
#include <sys/stat.h>
#include <sys/time.h>
#ifdef AUTH_KEY_ENABLE
#include <openssl/hmac.h>
#include <openssl/x509.h>
#endif
#else
#include "../udpst_alt1.h"
#endif
//
#include "cJSON.h"
#include "udpst_common.h"
#include "udpst_protocol.h"
#include "udpst.h"
#include "udpst_control.h"
#include "udpst_data.h"
#include "udpst_srates.h"
#ifndef __linux__
#include "../udpst_alt2.h"
#endif

//----------------------------------------------------------------------------
//
// Internal function prototypes
//
void signal_alrm(int);
void signal_exit(int);
int proc_parameters(int, char **, int);
int param_error(int, int, int);
int read_keyfile(int);
int server_finish(int);
int json_finish(void);
int proc_pstats_file(int, BOOL);
int proc_pstats_max(int);
int proc_pstats_rec(int);

//----------------------------------------------------------------------------
//
// Global data
//
#define NOAUTH_TEXT "ERROR: Built without authentication functionality\n"
int errConn = -1, monConn = -1, aggConn = -1; // Error, monitoring, and aggregate
char scratch[STRING_SIZE];                    // General purpose scratch buffer
struct configuration conf;                    // Configuration data structure
struct repository repo;                       // Repository of global data
struct connection *conn;                      // Connection table (array)
static volatile sig_atomic_t sig_alrm = 0;    // Interrupt indicator
static volatile sig_atomic_t sig_exit = 0;    // Interrupt indicator
struct epoll_event epoll_events[MAX_EPOLL_EVENTS];
char *boolText[]    = {"Disabled", "Enabled"};
char *rateAdjAlgo[] = {"B", "C"}; // Aligned to CHTA_RA_ALGO_x
//
cJSON *json_top = NULL, *json_output = NULL, *json_siArray = NULL;
char json_errbuf[STRING_SIZE], json_errbuf2[STRING_SIZE];

//----------------------------------------------------------------------------
// Function definitions
//----------------------------------------------------------------------------
//
// Program entry point
//
int main(int argc, char **argv) {
        pid_t pid;
        int i, j, var, var2, readyfds, fdpass, pristatus, secstatus;
        int appstatus = STATUS_ERROR, outputfd = STDOUT_FILENO, logfilefd = -1;
        struct itimerval itime;
        struct sigaction saction;
        struct stat statbuf;
        struct perfStatsMaximums *psM = &repo.psMaximums;
        struct perfStatsAverages *psA = &repo.psAverages;

        //
        // Sanity check that rate adjustment algorithm identifiers align with protocol
        //
        if (sizeof(rateAdjAlgo) / sizeof(char *) != CHTA_RA_ALGO_MAX + 1) {
                var = sprintf(scratch, "ERROR: Invalid number of rate adjustment algorithm identifiers\n");
                var = write(outputfd, scratch, var);
                return STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
        }
        for (var = CHTA_RA_ALGO_MIN; var <= CHTA_RA_ALGO_MAX; var++) {
                if (rateAdjAlgo[var] == NULL) {
                        var = sprintf(scratch, "ERROR: Null pointer for rate adjustment algorithm identifier\n");
                        var = write(outputfd, scratch, var);
                        return STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
                }
        }

        //
        // Verify and process parameters, initialize configuration and repository
        //
        if ((var = proc_parameters(argc, argv, outputfd)) != -1) {
                return STATUS_CONF_ERRBASE + var;
        }

        //
        // Read and store key entries if key file provided
        //
        if (conf.keyFile != NULL) {
                if ((var = read_keyfile(outputfd)) != -1) {
                        return STATUS_CONF_ERRBASE + var;
                }
        }

        //
        // Create top-level JSON output object if needed
        //
        if (conf.jsonOutput) {
                json_top = cJSON_CreateObject();
        }
        *json_errbuf  = '\0'; // Initialize to no error
        *json_errbuf2 = '\0'; // Initialize to no error

        //
        // Execute as daemon if requested
        //
        if (conf.isDaemon) {
                //
                // Open log file before child creation
                //
                if (conf.logFile != NULL) {
                        if ((logfilefd = open(conf.logFile, LOGFILE_FLAGS, LOGFILE_MODE)) < 0) {
                                var = snprintf(scratch, STRING_SIZE, "OPEN ERROR: <%s> %s\n", conf.logFile, strerror(errno));
                                var = write(outputfd, scratch, var);
                                return STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
                        }
                        if (fstat(logfilefd, &statbuf) < 0) {
                                var = snprintf(scratch, STRING_SIZE, "FSTAT ERROR: <%s> %s\n", conf.logFile, strerror(errno));
                                var = write(outputfd, scratch, var);
                                return STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
                        }
                        repo.logFileSize = (int) statbuf.st_size; // Initialize log file size
                        outputfd         = logfilefd;
                }
                //
                // Create child
                //
                if ((pid = fork()) < 0) {
                        var = sprintf(scratch, "ERROR: fork() failed\n");
                        var = write(outputfd, scratch, var);
                        return STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
                } else if (pid != 0) {
                        return STATUS_SUCCESS; // Parent exits
                }
                //
                // Initialize child
                //
                setsid();
                var = chdir("/");
                umask(0);
                if ((i = open("/dev/null", O_RDWR)) >= 0) {
                        dup2(i, STDIN_FILENO);
                        dup2(i, STDOUT_FILENO);
                        dup2(i, STDERR_FILENO);
                        if ((i != STDIN_FILENO) && (i != STDOUT_FILENO) && (i != STDERR_FILENO))
                                close(i);
                }
        }

        //
        // Initialize local copy of system time clock and seed RNG
        //
        clock_gettime(CLOCK_REALTIME, &repo.systemClock);
        tspeccpy(&repo.startTime, &repo.systemClock);
        srandom((unsigned int) repo.systemClock.tv_nsec);

        //
        // Print banner or initialize JSON output object
        //
        if (!conf.jsonOutput) {
                var = sprintf(scratch, SOFTWARE_TITLE "\nSoftware Ver: %s", SOFTWARE_VER);
                if (repo.isServer)
                        var += sprintf(&scratch[var], ", Protocol Ver: %d-%d", PROTOCOL_MIN, PROTOCOL_VER);
                else
                        var += sprintf(&scratch[var], ", Protocol Ver: %d", PROTOCOL_VER); // Client is always the latest
                var += sprintf(&scratch[var], ", Built: " __DATE__ " " __TIME__);
#ifdef RATE_LIMITING
                var += sprintf(&scratch[var], ", Rate Limiting via '-B mbps'");
#endif // RATE_LIMITING
                scratch[var++] = '\n';
                var            = write(outputfd, scratch, var);
                //
                var = 0;
                if (conf.ipv6Only)
                        var = IPV6_ADDSIZE;
                if (conf.traditionalMTU)
                        i = MAX_TPAYLOAD_SIZE - var;
                else
                        i = MAX_PAYLOAD_SIZE - var;
                if (conf.jumboStatus)
                        j = MAX_JPAYLOAD_SIZE - var;
                else
                        j = i;
                if (repo.isServer)
                        var = sprintf(scratch, "Mode: Server, Payload Default[Max]: %d[%d]", i, j);
                else
                        var = sprintf(scratch, "Mode: Client, Payload Default[Max]: %d[%d]", i, j);
#ifdef AUTH_KEY_ENABLE
                var += sprintf(&scratch[var], ", Auth: Available");
#else
                var += sprintf(&scratch[var], ", Auth: Unavailable");
#endif // AUTH_KEY_ENABLE
#ifdef ADD_HEADER_CSUM
                var += sprintf(&scratch[var], ", Checksum: On");
#else
                var += sprintf(&scratch[var], ", Checksum: Off");
#endif // ADD_HEADER_CSUM
                var += sprintf(&scratch[var], ", Optimizations:");
#ifdef HAVE_SENDMMSG
                var += sprintf(&scratch[var], " SendMMsg()");
#ifdef HAVE_GSO
                var += sprintf(&scratch[var], "+GSO");
#endif // HAVE_GSO
#endif // HAVE_SENDMMSG
#ifdef HAVE_RECVMMSG
                var += sprintf(&scratch[var], " RecvMMsg()+Trunc");
#endif // HAVE_RECVMMSG
                scratch[var++] = '\n';
                var            = write(outputfd, scratch, var);
        } else {
                //
                // Add initial items to top-level object
                //
                if (!conf.jsonBrief) {
                        cJSON_AddNumberToObject(json_top, "IPLayerMaxConnections", MAX_MC_COUNT);
                        cJSON_AddNumberToObject(json_top, "IPLayerMaxIncrementalResult",
                                                (MAX_TESTINT_TIME * MSECINSEC) / MIN_SUBINT_PERIOD);
                        cJSON *json_supported = cJSON_CreateObject();
                        cJSON_AddStringToObject(json_supported, "SoftwareVersion", SOFTWARE_VER);
                        cJSON_AddNumberToObject(json_supported, "ControlProtocolVersion", PROTOCOL_VER);
                        cJSON_AddStringToObject(json_supported, "Metrics", "IPLR,Sampled_RTT,IPDV,IPRR,RIPR");
                        cJSON_AddItemToObject(json_top, "IPLayerCapSupported", json_supported);
                }
        }

        //
        // Allocate and initialize buffers
        //
        repo.sendingRates = calloc(1, MAX_SENDING_RATES * sizeof(struct sendingRate));
        repo.sndBuffer    = calloc(1, SND_BUFFER_SIZE);
        repo.defBuffer    = calloc(1, RCV_BUFFER_SIZE);
        repo.randData     = malloc(MAX_JPAYLOAD_SIZE);
        repo.sndBufRand   = malloc(SND_BUFFER_SIZE);
        conn              = malloc(conf.maxConnections * sizeof(struct connection));
        if (repo.sendingRates == NULL || repo.sndBuffer == NULL || repo.defBuffer == NULL || repo.randData == NULL ||
            repo.sndBufRand == NULL || conn == NULL) {
                var = sprintf(scratch, "ERROR: Memory allocation(s) failed\n");
                var = write(outputfd, scratch, var);
                return STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
        }
        for (i = 0; i < conf.maxConnections; i++)
                init_conn(i, FALSE);
        for (i = 0; i < (int) (MAX_JPAYLOAD_SIZE / sizeof(int)); i++)
                ((int *) repo.randData)[i] = random();

        //
        // Define sending rate table
        //
        if ((var = def_sending_rates()) > 0) {
                var = write(outputfd, scratch, var);
                return STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
        }

        //
        // Display resulting sending rate table if requested and exit
        //
        if (conf.showSendingRates) {
                show_sending_rates(outputfd);
                return STATUS_SUCCESS;
        }

        //
        // Check for needed clock resolution
        //
#ifndef DISABLE_INT_TIMER
        if (clock_getres(CLOCK_REALTIME, &repo.systemClock) == -1) {
                var = sprintf(scratch, "CLOCK_GETRES ERROR: %s\n", strerror(errno));
                var = write(outputfd, scratch, var);
                return STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
        }
        if (repo.systemClock.tv_nsec > 1) {
                var =
                    sprintf(scratch, "ERROR: Clock resolution (%ld ns) out of range [see compile-time option DISABLE_INT_TIMER]\n",
                            repo.systemClock.tv_nsec);
                var = write(outputfd, scratch, var);
                return STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
        }
        clock_gettime(CLOCK_REALTIME, &repo.systemClock); // Reinitialize local copy of system time clock
#endif

        //
        // Set alarm signal handler
        //
#ifndef DISABLE_INT_TIMER
        saction.sa_handler = signal_alrm;
        sigemptyset(&saction.sa_mask);
        saction.sa_flags = SA_RESTART;
        if (sigaction(SIGALRM, &saction, NULL) != 0) {
                var = sprintf(scratch, "SIGALRM ERROR: %s\n", strerror(errno));
                var = write(outputfd, scratch, var);
                return STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
        }
#endif

        //
        // Create system interval timer used to drive all local timers
        //
#ifndef DISABLE_INT_TIMER
        itime.it_interval.tv_sec = itime.it_value.tv_sec = 0;
        itime.it_interval.tv_usec = itime.it_value.tv_usec = MIN_INTERVAL_USEC;
        if (setitimer(ITIMER_REAL, &itime, NULL) != 0) {
                var = sprintf(scratch, "ITIMER ERROR: %s\n", strerror(errno));
                var = write(outputfd, scratch, var);
                return STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
        }
#endif

        //
        // Set exit signal handler
        //
        saction.sa_handler = signal_exit;
        sigemptyset(&saction.sa_mask);
        saction.sa_flags = 0;
        pristatus        = 0;
        pristatus += sigaction(SIGTERM, &saction, NULL);
        pristatus += sigaction(SIGINT, &saction, NULL);
        pristatus += sigaction(SIGQUIT, &saction, NULL);
        pristatus += sigaction(SIGTSTP, &saction, NULL);
        if (pristatus != 0) {
                var = sprintf(scratch, "ERROR: Unable to install exit signal handler\n");
                var = write(outputfd, scratch, var);
                return STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
        }

        //
        // Open epoll file descriptor to process I/O events
        //
        if ((repo.epollFD = epoll_create1(0)) < 0) {
                var = sprintf(scratch, "ERROR: Unable to open epoll file descriptor\n");
                var = write(outputfd, scratch, var);
                return STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
        }

        //
        // Set standard FDs as non-blocking
        //
        pristatus = 0;
        var       = fcntl(STDIN_FILENO, F_GETFL, 0);
        pristatus += fcntl(STDIN_FILENO, F_SETFL, var | O_NONBLOCK);
        var = fcntl(STDOUT_FILENO, F_GETFL, 0);
        pristatus += fcntl(STDOUT_FILENO, F_SETFL, var | O_NONBLOCK);
        var = fcntl(STDERR_FILENO, F_GETFL, 0);
        pristatus += fcntl(STDERR_FILENO, F_SETFL, var | O_NONBLOCK);
        if (pristatus != 0) {
                var       = sprintf(scratch, "ERROR: Unable to modify standard I/O FDs\n");
                var       = write(outputfd, scratch, var);
                appstatus = STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
                sig_exit  = TRUE;
        }

        //
        // Create default connection for console, log file or null output
        //
        if (!sig_exit) {
                //
                // Select FD and connection type
                //
                if (!conf.isDaemon) {
                        var  = STDIN_FILENO;
                        var2 = T_CONSOLE;
                } else {
                        if (conf.logFile != NULL) {
                                var  = logfilefd;
                                var2 = T_LOG;
                        } else {
                                var  = STDIN_FILENO;
                                var2 = T_NULL;
                        }
                }
                errConn = new_conn(var, NULL, 0, var2, &recv_proc, &null_action);
                if (conf.verbose)
                        monConn = errConn;
                if (!repo.isServer)
                        aggConn = errConn; // Use initial connection as aggregate connection
        }

        //
        // Display key file info if needed
        //
        if (!sig_exit && conf.verbose && conf.keyFile != NULL) {
                var = sprintf(scratch, "Authentication keys read from key file: %d\n", repo.keyCount);
                send_proc(monConn, scratch, var);
                if (conf.debug) {
                        for (i = 0; i < repo.keyCount; i++) {
                                var = sprintf(scratch, "  %3d,%s\n", repo.key[i].id, repo.key[i].key);
                                send_proc(monConn, scratch, var);
                        }
                }
        }

        //
        // If specified, validate server IP addresses or resolve names into IP addresses
        //
        for (i = 0; i < repo.serverCount; i++) {
                if ((var = sock_mgmt(-1, repo.server[i].name, 0, repo.server[i].ip, SMA_LOOKUP)) != 0) {
                        send_proc(errConn, scratch, var);
                        appstatus = STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
                        if (!repo.isServer && conf.jsonOutput) {
                                tspeccpy(&conn[errConn].endTime, &repo.systemClock); // Schedule immediate exit
                        } else {
                                sig_exit = TRUE;
                        }
                        break;
                }
        }

        //
        // If server, create a connection for control port to process inbound setup requests,
        // else create connections for client testing and send setup requests to server(s)
        //
        if (appstatus == STATUS_ERROR) { // If still set to default error status (i.e., no explicit errors so far)
                if (repo.isServer) {
                        if ((i = new_conn(-1, repo.server[0].ip, repo.server[0].port, T_UDP, &recv_proc, &service_setupreq)) < 0) {
                                appstatus = STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
                                sig_exit  = TRUE;
                        } else {
                                if (conf.psFile != NULL) { // Initialize performance statistics
                                        if ((var = proc_pstats_file(i, TRUE)) > 0) {
                                                send_proc(errConn, scratch, var);
                                                appstatus = STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
                                                sig_exit  = TRUE;
                                        }
                                }
                                if (!sig_exit && conf.verbose) {
                                        var = sprintf(scratch, "[%d]Awaiting setup requests on %s:%d\n", i, conn[i].locAddr,
                                                      conn[i].locPort);
                                        send_proc(monConn, scratch, var);
                                }
                        }
                } else {
                        var2 = 0; // Server index (distribute connections across servers)
                        for (j = 0; j < conf.maxConnCount; j++) {
                                if ((i = new_conn(-1, NULL, 0, T_UDP, &recv_proc, &service_setupresp)) < 0) {
                                        appstatus = STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
                                        if (conf.jsonOutput) {
                                                tspeccpy(&conn[errConn].endTime, &repo.systemClock); // Schedule immediate exit
                                        } else {
                                                sig_exit = TRUE;
                                        }
                                        break;
                                } else if (send_setupreq(i, j, var2) < 0) {
                                        appstatus = STATUS_INIT_ERRBASE + ERROR_INIT_GENERIC;
                                        if (conf.jsonOutput) {
                                                tspeccpy(&conn[errConn].endTime, &repo.systemClock); // Schedule immediate exit
                                        } else {
                                                sig_exit = TRUE;
                                        }
                                        break;
                                }
                                if (++var2 >= repo.serverCount) // Step to next server and restart list when needed
                                        var2 = 0;
                        }
                }
        }

        //
        // Primary control loop
        //
        repo.idleConnIndex = repo.maxConnIndex; // Save idle connection index
        while (!sig_exit) {
#ifdef DISABLE_INT_TIMER
                sig_alrm = 1; // Simulate expiry of system interval timer
#endif
                //
                // Await ready FD(s) OR an alarm signal interrupt
                //
                var = -1;
                if (sig_alrm > 0)
                        var = 0; // Return immediately if alarm was already received
                readyfds = epoll_wait(repo.epollFD, epoll_events, MAX_EPOLL_EVENTS, var);

                //
                // Process FD(s)
                //
                if (readyfds > 0) {
                        if (conf.psFile != NULL) { // Update performance statistics
                                psA->fdReadyCount++;
                                psA->fdReadyTotal += (unsigned int) readyfds;
                                if ((unsigned int) readyfds > psM->fdReadySize)
                                        psM->fdReadySize = (unsigned int) readyfds;
                        }
                        fdpass = 0;
                        do {
                                //
                                // Do single read (up to RECVMMSG_SIZE) from each ready FD
                                //
                                var2 = 0; // Track if any data is read on this pass
                                for (j = 0; j < readyfds; j++) {
                                        //
                                        // Extract connection from user data
                                        //
                                        i = (int) epoll_events[j].data.u32;
                                        if (i < 0 || i > repo.maxConnIndex) {
                                                if (fdpass == 0) {
                                                        var = sprintf(scratch, "ERROR: Invalid epoll_wait user data %d\n", i);
                                                        send_proc(errConn, scratch, var);
                                                }
                                                continue;
                                        } else if (conn[i].fd < 0) {
                                                if (fdpass == 0) {
                                                        var = sprintf(scratch, "[%d]ERROR: Invalid fd (%d) from epoll_wait\n", i,
                                                                      conn[i].fd);
                                                        send_proc(errConn, scratch, var);
                                                }
                                                continue;
                                        }

                                        //
                                        // Set connection as data ready on first pass, else check if all data has been read
                                        //
                                        if (fdpass == 0) {
                                                conn[i].dataReady = TRUE;
                                        } else if (!conn[i].dataReady) {
                                                continue; // Nothing to do for this connection
                                        }

                                        //
                                        // Update local copy of system time clock
                                        //
                                        clock_gettime(CLOCK_REALTIME, &repo.systemClock);

                                        //
                                        // Execute primary and secondary actions
                                        //
                                        secstatus = 0;
                                        pristatus = (conn[i].priAction)(i);
                                        if (pristatus > 0) {
                                                var2++; // Indicate data was read on this pass
                                                secstatus = (conn[i].secAction)(i);
                                        } else if (pristatus == 0) {
                                                conn[i].dataReady = FALSE; // Indicate all data has been read from this connection
                                        }

                                        //
                                        // Check for close/cleanup request
                                        //
                                        if ((pristatus < 0) || (secstatus < 0)) {
                                                init_conn(i, TRUE);
                                        }
                                        if (sig_exit)
                                                break;
                                }
                                fdpass++;
                                if (sig_exit)
                                        break;
                        } while (var2 > 0 && sig_alrm == 0); // Do another pass if any data was read AND alarm hasn't fired
                }

                //
                // Process timers
                //
                if (sig_alrm > 0) {
                        if (conf.psFile != NULL) { // Update performance statistics
                                if ((var = (int) sig_alrm) > 1) {
                                        psA->timCoalesceCount++;
                                        psA->timCoalesceTotal += (unsigned int) var;
                                        if ((unsigned int) var > psM->timCoalesceSize)
                                                psM->timCoalesceSize = (unsigned int) var;
                                }
                        }
                        //
                        // Clear alarm signal counter
                        //
                        sig_alrm = 0;

                        //
                        // Update local copy of system time clock
                        //
                        clock_gettime(CLOCK_REALTIME, &repo.systemClock);

                        //
                        // Check each connection for timer expiry
                        //
                        for (i = 0; i <= repo.maxConnIndex; i++) {
                                //
                                // Check connection end time first
                                //
                                if (tspecisset(&conn[i].endTime)) {
                                        if (tspeccmp(&repo.systemClock, &conn[i].endTime, >)) {
                                                var2 = 0; // End time message length already output
                                                if (repo.isServer) {
                                                        var2 = server_finish(i); // Finalize server processing
                                                        if (conf.oneTest) {      // Shutdown server after one test
                                                                appstatus = repo.endTimeStatus;
                                                                sig_exit  = TRUE;
                                                        }
                                                } else {
                                                        if (i == aggConn) {
                                                                if (conf.jsonOutput) {
                                                                        appstatus = json_finish(); // Finalize JSON processing
                                                                } else {
                                                                        appstatus = repo.endTimeStatus;
                                                                }
                                                                sig_exit = TRUE;
                                                        } else if (conn[i].testAction == TEST_ACT_TEST) {
                                                                // Decrement active test count if closed while active
                                                                if (--repo.actConnCount < 0)
                                                                        repo.actConnCount = 0;
                                                        }
                                                }
                                                if (var2 == 0 && conf.verbose) {
                                                        var = sprintf(scratch, "[%d]End time reached\n", i);
                                                        send_proc(monConn, scratch, var);
                                                }
                                                init_conn(i, TRUE);
                                                continue;
                                        }
                                }

                                //
                                // Must be in data state to continue
                                //
                                if (conn[i].state != S_DATA)
                                        continue;

                                //
                                // Process timer action routines using elapsed time
                                //
                                var2 = 0;
                                if (tspecisset(&conn[i].timer1Thresh)) {
                                        if (tspeccmp(&repo.systemClock, &conn[i].timer1Thresh, >)) {
                                                (conn[i].timer1Action)(i);
                                                var2++;
                                        }
                                }
                                if (tspecisset(&conn[i].timer2Thresh)) {
                                        if (tspeccmp(&repo.systemClock, &conn[i].timer2Thresh, >)) {
                                                (conn[i].timer2Action)(i);
                                                var2++;
                                        }
                                }
                                if (tspecisset(&conn[i].timer3Thresh)) {
                                        if (tspeccmp(&repo.systemClock, &conn[i].timer3Thresh, >)) {
                                                (conn[i].timer3Action)(i);
                                                var2++;
                                        }
                                }
                                if (var2 > 0) { // Update local copy of system time clock if work was done
                                        clock_gettime(CLOCK_REALTIME, &repo.systemClock);
                                }
                        }

                        //
                        // Adjust system interval timer (if needed) based on server connection count
                        //
#ifndef DISABLE_INT_TIMER
                        if (repo.isServer) {
                                var2 = 0;
                                if (repo.maxConnIndex > repo.idleConnIndex) {
                                        if (itime.it_interval.tv_usec != MIN_INTERVAL_USEC)
                                                var2 = MIN_INTERVAL_USEC; // Set interval timer for testing
                                } else {
                                        if (itime.it_interval.tv_usec != IDLE_INTERVAL_USEC)
                                                var2 = IDLE_INTERVAL_USEC; // Set interval timer for idling
                                }
                                if (var2 > 0) {
                                        itime.it_interval.tv_sec = itime.it_value.tv_sec = 0;
                                        itime.it_interval.tv_usec = itime.it_value.tv_usec = (suseconds_t) var2;
                                        if (setitimer(ITIMER_REAL, &itime, NULL) != 0) {
                                                var = sprintf(scratch, "ITIMER ERROR: %s\n", strerror(errno));
                                                send_proc(errConn, scratch, var);
                                                sig_exit = TRUE;
                                        }
                                }
                        }
#endif
                }
        }

        //
        // Close files and epoll FD
        //
        if (logfilefd >= 0)
                close(logfilefd);
        if (repo.epollFD >= 0)
                close(repo.epollFD);
        if (repo.intfFD >= 0)
                close(repo.intfFD);
        if (repo.intfFDAlt >= 0)
                close(repo.intfFDAlt);

        //
        // Cleanup and free memory
        //
        free(repo.sendingRates);
        free(repo.sndBuffer);
        free(repo.defBuffer);
        free(repo.randData);
        free(repo.sndBufRand);
        free(conn);
        if (repo.psBuffer != NULL)
                free(repo.psBuffer);

        //
        // Stop system timer
        //
        timerclear(&itime.it_interval);
        timerclear(&itime.it_value);
        setitimer(ITIMER_REAL, &itime, NULL);

        //
        // Reset standard FDs to normal
        //
        var = fcntl(STDIN_FILENO, F_GETFL, 0);
        fcntl(STDIN_FILENO, F_SETFL, var & ~O_NONBLOCK);
        var = fcntl(STDOUT_FILENO, F_GETFL, 0);
        fcntl(STDOUT_FILENO, F_SETFL, var & ~O_NONBLOCK);
        var = fcntl(STDERR_FILENO, F_GETFL, 0);
        fcntl(STDERR_FILENO, F_SETFL, var & ~O_NONBLOCK);

        return appstatus;
}
//----------------------------------------------------------------------------
//
// Signal handlers
//
void signal_alrm(int signal) {
        (void) (signal);

        //
        // Increment alarm signal indicator
        //
        sig_alrm++;

        return;
}
void signal_exit(int signal) {
        (void) (signal);

        //
        // Set exit signal indicator
        //
        sig_exit = TRUE;

        return;
}
//----------------------------------------------------------------------------
//
// Process command-line parameters
//
int proc_parameters(int argc, char **argv, int fd) {
        int i, j, var, value;
        char *lbuf, *optstring = "ud46C:x1evsf:jTDXSO:B:ri:oRa:y:K:m:G:nI:t:P:p:A:b:L:U:F:c:h:q:E:Ml:k:Z:?";

        //
        // Clear configuration and global repository data
        //
        memset(&conf, 0, sizeof(conf));
        memset(&repo, 0, sizeof(repo));

        //
        // Parse direction and port number parameters
        //
        value            = opterr;
        opterr           = 0;
        conf.controlPort = DEF_CONTROL_PORT;
        while ((i = getopt(argc, argv, optstring)) != -1) {
                switch (i) {
                case 'u':
                        conf.usTesting = TRUE;
                        break;
                case 'd':
                        conf.dsTesting = TRUE;
                        break;
                case 'p':
                        value = atoi(optarg);
                        if ((var = param_error(value, MIN_CONTROL_PORT, MAX_CONTROL_PORT)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.controlPort = value;
                        break;
                }
        }

        //
        // Save hostname/IP of servers or IP of local interface on server (allow port number suffix)
        //
        repo.server[0].name  = NULL;
        repo.server[0].ip[0] = '\0';
        repo.server[0].port  = conf.controlPort;
        for (i = 0, j = optind; j < argc; i++, j++) {
                if (repo.serverCount >= MAX_MC_COUNT) {
                        var = sprintf(scratch, "ERROR: Server count exceeds maximum (%d)\n", MAX_MC_COUNT);
                        var = write(fd, scratch, var);
                        return ERROR_CONF_GENERIC;
                }
                //
                // Parse IP address/port as: <IPv4>, <IPv4>:<port>, <IPv6>, or [<IPv6>]:<port> (see RFC5952)
                //
                var = 0; // A value of one indicates IP address has port suffix (anything else means no port suffix)
                if (*argv[j] == '[') {
                        argv[j]++; // Adjust base pointer past '['
                        if ((lbuf = strchr(argv[j], ']')) != NULL)
                                *lbuf++ = '\0'; // Remove trailing ']' and step to expected ':'
                        if (lbuf == NULL || *lbuf != ':') {
                                var = sprintf(scratch, "ERROR: Invalid format for IPv6 address with port number\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        var++;
                } else if ((lbuf = strchr(argv[j], ':')) != NULL) {
                        var++;
                        if (strchr(lbuf + 1, ':') != NULL) // Check for second ':'
                                var++;
                }
                value = conf.controlPort;
                if (var == 1) { // Port suffix present
                        if (*lbuf == ':') {
                                *lbuf++ = '\0';       // Remove ':' and step to port number
                                value   = atoi(lbuf); // Convert to numeric
                                if ((var = param_error(value, MIN_CONTROL_PORT, MAX_CONTROL_PORT)) > 0) {
                                        var = write(fd, scratch, var);
                                        return ERROR_CONF_GENERIC;
                                }
                        }
                }
                repo.server[i].name = argv[j];
                repo.server[i].port = value;
                repo.serverCount++;
        }

        //
        // Validate direction parameters and determine mode
        //
        if (conf.usTesting && conf.dsTesting) {
                var = sprintf(scratch, "ERROR: %s and %s options are mutually exclusive\n", USTEST_TEXT, DSTEST_TEXT);
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        } else if (!conf.usTesting && !conf.dsTesting) {
                repo.isServer = TRUE;
                if (repo.serverCount > 1) {
                        var = sprintf(scratch, "ERROR: Server only allows one local bind address or hostname\n");
                        var = write(fd, scratch, var);
                        return ERROR_CONF_GENERIC;
                }
        } else if (repo.serverCount == 0) {
                var = sprintf(scratch, "ERROR: Server hostname or IP address required when client\n");
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        }

        //
        // Continue to initialize non-zero configuration data
        //
        if (!repo.isServer) {
                conf.maxConnections = MAX_CLIENT_CONN;
        } else {
                conf.maxConnections = MAX_SERVER_CONN;
        }
        conf.addrFamily   = AF_UNSPEC;
        conf.minConnCount = DEF_MC_COUNT;
        conf.maxConnCount = DEF_MC_COUNT;
        conf.errSuppress  = TRUE;
        conf.jumboStatus  = DEF_JUMBO_STATUS;
        conf.rateAdjAlgo  = DEF_RA_ALGO;
        conf.useOwDelVar  = DEF_USE_OWDELVAR;
        conf.ignoreOooDup = DEF_IGNORE_OOODUP;
        conf.seqNumAdjust = DEF_SEQNUM_ADJ;
        if (!repo.isServer) {
                // Default values
                conf.dscpEcn     = DEF_DSCPECN_BYTE;
                conf.srIndexConf = DEF_SRINDEX_CONF;
                conf.testIntTime = DEF_TESTINT_TIME;
        } else {
                // Configured maximums
                conf.dscpEcn     = MAX_DSCPECN_BYTE;
                conf.srIndexConf = MAX_SRINDEX_CONF;
                conf.testIntTime = MAX_TESTINT_TIME;
        }
        conf.subIntPeriod   = DEF_SUBINT_PERIOD;
        conf.sockSndBuf     = DEF_SOCKET_BUF;
        conf.sockRcvBuf     = DEF_SOCKET_BUF;
        conf.lowThresh      = DEF_LOW_THRESH;
        conf.upperThresh    = DEF_UPPER_THRESH;
        conf.trialInt       = DEF_TRIAL_INT;
        conf.slowAdjThresh  = DEF_SLOW_ADJ_TH;
        conf.highSpeedDelta = DEF_HS_DELTA;
        conf.seqErrThresh   = DEF_SEQ_ERR_TH;
        conf.logFileMax     = DEF_LOGFILE_MAX * 1000;
        //
        // Continue to initialize non-zero repository data
        //
        repo.epollFD       = -1;           // No file descriptor
        repo.maxConnIndex  = -1;           // No connections allocated
        repo.endTimeStatus = STATUS_ERROR; // Default to unspecified error, require explicit success
        repo.intfFD        = -1;           // No file descriptor
        repo.intfFDAlt     = -1;           // No file descriptor
        repo.keyIndex      = -1;           // No key index (used when client)

        //
        // Parse remaining parameters
        //
        optind = 0;
        opterr = value;
        while ((i = getopt(argc, argv, optstring)) != -1) {
                switch (i) {
                case '4':
                        conf.addrFamily = AF_INET;
                        conf.ipv4Only   = TRUE;
                        break;
                case '6':
                        conf.addrFamily = AF_INET6;
                        conf.ipv6Only   = TRUE;
                        break;
                case 'C':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: Multi-connection count only set by client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        if ((lbuf = strchr(optarg, '-')) != NULL)
                                *lbuf = '\0';
                        value = atoi(optarg);
                        if ((var = param_error(value, MIN_MC_COUNT, MAX_MC_COUNT)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.minConnCount = value;
                        if (lbuf != NULL) {
                                value = atoi(++lbuf);
                                if ((var = param_error(value, MIN_MC_COUNT, MAX_MC_COUNT)) > 0) {
                                        var = write(fd, scratch, var);
                                        return ERROR_CONF_GENERIC;
                                }
                        } else { // No max specified
                                if (value < repo.serverCount)
                                        value = repo.serverCount;
                        }
                        if (value < repo.serverCount) {
                                var = sprintf(scratch, "ERROR: Maximum multi-connection count must be >= server count\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.maxConnCount = value;
                        break;
                case 'x':
                        if (!repo.isServer) {
                                var = sprintf(scratch, "ERROR: Execution as daemon only valid when server\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.isDaemon = TRUE;
                        break;
                case '1':
                        if (!repo.isServer) {
                                var = sprintf(scratch, "ERROR: One test execution only valid when server\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.oneTest = TRUE;
                        break;
                case 'e':
                        conf.errSuppress = FALSE;
                        break;
                case 'v':
                        conf.verbose = TRUE;
                        break;
                case 's':
                        conf.summaryOnly = TRUE;
                        break;
                case 'f':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: Ouput format options only available to client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        if (strcasecmp(optarg, "json") == 0) {
                                conf.jsonOutput = TRUE;
                        } else if (strcasecmp(optarg, "jsonb") == 0) {
                                conf.jsonOutput = TRUE;
                                conf.jsonBrief  = TRUE;
                        } else if (strcasecmp(optarg, "jsonf") == 0) {
                                conf.jsonOutput    = TRUE;
                                conf.jsonFormatted = TRUE;
                        } else {
                                var = sprintf(scratch, "ERROR: '%s' is not a valid output format\n", optarg);
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        break;
                case 'j':
                        conf.jumboStatus = !DEF_JUMBO_STATUS; // Not the default
                        break;
                case 'T':
                        conf.traditionalMTU = TRUE;
                        break;
                case 'D':
                        conf.debug = TRUE;
                        break;
                case 'X':
                        conf.randPayload = TRUE;
                        break;
                case 'S':
                        conf.showSendingRates = TRUE;
                        break;
                case 'O':
                        if (conf.usTesting && !repo.isServer) {
                                var = sprintf(scratch, "ERROR: Client output file only valid for downstream testing\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        lbuf = optarg;
                        if (*lbuf == '+') {
                                lbuf++;
                                conf.outputFileAll = TRUE; // Export metadata for all load PDUs
                        }
                        conf.outputFile = lbuf;
                        break;
                case 'B':
                        if (repo.isServer) {
                                var = MAX_SERVER_BW;
                        } else {
                                var = MAX_CLIENT_BW;
                        }
                        value = atoi(optarg);
                        if ((var = param_error(value, MIN_REQUIRED_BW, var)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.maxBandwidth = value; // Zero value allowed but is same as default of not specified
                        break;
                case 'r':
                        conf.showLossRatio = TRUE;
                        break;
                case 'i':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: Bimodal option only available to client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        lbuf = optarg;
                        if (*lbuf == '-') {
                                lbuf++;
                        }
                        value = atoi(lbuf);
                        if ((var = param_error(value, MIN_BIMODAL_COUNT, MAX_BIMODAL_COUNT)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        if (lbuf != optarg) {
                                conf.srAdjSuppCount = value; // Set suppression count equal to bimodal count if prefix is present
                        }
                        conf.bimodalCount = value;
                        break;
                case 'o':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: One-Way Delay option only set by client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.useOwDelVar = !DEF_USE_OWDELVAR; // Not the default
                        break;
                case 'R':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: Option to ignore Out-of-Order/Duplicates only set by client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.ignoreOooDup = !DEF_IGNORE_OOODUP; // Not the default
                        break;
                case 'a':
#ifdef AUTH_KEY_ENABLE
                        if (strlen(optarg) > AUTH_KEY_SIZE) {
                                var = sprintf(scratch, "ERROR: Authentication key exceeds %d characters\n", AUTH_KEY_SIZE);
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        strncpy(conf.authKey, optarg, AUTH_KEY_SIZE + 1);
                        conf.authKey[AUTH_KEY_SIZE] = '\0';
#else
                        var = sprintf(scratch, NOAUTH_TEXT);
                        var = write(fd, scratch, var);
                        return ERROR_CONF_GENERIC;
#endif
                        break;
                case 'y':
#ifdef AUTH_KEY_ENABLE
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: Authentication key ID only set by client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        value = atoi(optarg);
                        if ((var = param_error(value, MIN_KEY_ID, MAX_KEY_ID)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.keyId = value;
#else
                        var = sprintf(scratch, NOAUTH_TEXT);
                        var = write(fd, scratch, var);
                        return ERROR_CONF_GENERIC;
#endif
                        break;
                case 'K':
#ifdef AUTH_KEY_ENABLE
                        conf.keyFile = optarg;
#else
                        var = sprintf(scratch, NOAUTH_TEXT);
                        var = write(fd, scratch, var);
                        return ERROR_CONF_GENERIC;
#endif
                        break;
                case 'm':
                        // Server will use as configured maximum
                        value = (int) strtol(optarg, NULL, 0); // Allow hex values (0x00-0xff)
                        if ((var = param_error(value, MIN_DSCPECN_BYTE, MAX_DSCPECN_BYTE)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.dscpEcn = value;
                        break;
                case 'G':
                        if (!repo.isServer) {
                                var = sprintf(scratch, "ERROR: Performance statistics file only valid when server\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.psFile = optarg;
                        break;
                case 'n':
                        conf.seqNumAdjust = !DEF_SEQNUM_ADJ; // Not the default
                        break;
                case 'I':
                        // Server will use as configured maximum
                        lbuf = optarg;
                        if (*lbuf == SRIDX_ISSTART_PREFIX) {
                                lbuf++;
                                conf.srIndexIsStart = TRUE; // Use SR index as starting point instead of static value
                        }
                        value = atoi(lbuf);
                        if ((var = param_error(value, MIN_SRINDEX_CONF, MAX_SRINDEX_CONF)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.srIndexConf = value;
                        break;
                case 't':
                        // Server will use as configured maximum
                        value = atoi(optarg);
                        if ((var = param_error(value, MIN_TESTINT_TIME, MAX_TESTINT_TIME)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.testIntTime = value;
                        break;
                case 'P':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: Sub-interval period only set by client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        value = atoi(optarg);
                        if (value >= 1 && value <= 10)
                                value *= MSECINSEC; // Allow legacy value in seconds (1-10)
                        if ((var = param_error(value, MIN_SUBINT_PERIOD, MAX_SUBINT_PERIOD)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.subIntPeriod = value;
                        break;
                case 'A':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: Rate adjustment algorithm only set by client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        value = 0;
                        for (var = CHTA_RA_ALGO_MIN; var <= CHTA_RA_ALGO_MAX; var++) {
                                if (strcasecmp(optarg, rateAdjAlgo[var]) == 0) {
                                        value = var;
                                        break;
                                }
                        }
                        if (var <= CHTA_RA_ALGO_MAX) {
                                conf.rateAdjAlgo = value;
                        } else {
                                var = sprintf(scratch, "ERROR: '%s' is not a valid rate adjustment algorithm\n", optarg);
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        break;
                case 'b':
                        value = atoi(optarg);
                        if ((var = param_error(value, MIN_SOCKET_BUF, MAX_SOCKET_BUF)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.sockSndBuf = conf.sockRcvBuf = value;
                        break;
                case 'L':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: Low delay variation threshold only set by client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        value = atoi(optarg);
                        if ((var = param_error(value, MIN_LOW_THRESH, MAX_LOW_THRESH)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.lowThresh = value;
                        break;
                case 'U':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: Upper delay variation threshold only set by client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        value = atoi(optarg);
                        if ((var = param_error(value, MIN_UPPER_THRESH, MAX_UPPER_THRESH)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.upperThresh = value;
                        break;
                case 'F':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: Status feedback/trial interval only set by client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        value = atoi(optarg);
                        if ((var = param_error(value, MIN_TRIAL_INT, MAX_TRIAL_INT)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.trialInt = value;
                        break;
                case 'c':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: Congestion slow adjustment threshold only set by client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        value = atoi(optarg);
                        if ((var = param_error(value, MIN_SLOW_ADJ_TH, MAX_SLOW_ADJ_TH)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.slowAdjThresh = value;
                        break;
                case 'h':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: High-speed delta only set by client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        value = atoi(optarg);
                        if ((var = param_error(value, MIN_HS_DELTA, MAX_HS_DELTA)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.highSpeedDelta = value;
                        break;
                case 'q':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: Sequence error threshold only set by client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        value = atoi(optarg);
                        if ((var = param_error(value, MIN_SEQ_ERR_TH, MAX_SEQ_ERR_TH)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.seqErrThresh = value;
                        break;
                case 'E':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: Local interface option only available to client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        lbuf = optarg;
                        if (*lbuf == '+') {
                                lbuf++;
                                conf.intfBind = TRUE; // Bind to the specified interface
                        }
                        j = strlen(lbuf) - 1;
                        if (j >= 0 && lbuf[j] == ',') {
                                lbuf[j]           = '\0';
                                conf.intfShAltDir = TRUE; // Show traffic rate in alternate direction
                        }
                        strncpy(conf.intfName, lbuf, IFNAMSIZ + 1);
                        conf.intfName[IFNAMSIZ] = '\0';
                        break;
                case 'M':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: Maximum from local interface only available to client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.intfForMax = TRUE;
                        break;
                case 'l':
                        if (!repo.isServer) {
                                var = sprintf(scratch, "ERROR: Log file only valid when server\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.logFile = optarg;
                        break;
                case 'k':
                        if (!repo.isServer) {
                                var = sprintf(scratch, "ERROR: Log file maximum size only valid when server\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        value = atoi(optarg);
                        if ((var = param_error(value, MIN_LOGFILE_MAX, MAX_LOGFILE_MAX)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.logFileMax = value * 1000;
                        break;
                case 'Z':
                        if (repo.isServer) {
                                var = sprintf(scratch, "ERROR: ECN CE threshold only set by client\n");
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
#ifndef HAVE_RECVMMSG
                        var = sprintf(scratch, "ERROR: ECN CE threshold requires RecvMMsg() optimization\n");
                        var = write(fd, scratch, var);
                        return ERROR_CONF_GENERIC;
#endif
                        value = atoi(optarg);
                        if ((var = param_error(value, MIN_ECN_CE_TH, MAX_ECN_CE_TH)) > 0) {
                                var = write(fd, scratch, var);
                                return ERROR_CONF_GENERIC;
                        }
                        conf.ecnCEThresh = value;
                        break;
                case '?':
                        var = sprintf(scratch,
                                      "%s\nUsage: %s [option]... [server[:<port>]]...\n\n"
                                      "Specify '-u' or '-d' to test as a client (server parameter(s) required), else\n"
                                      "run as a server and await client test requests (server parameter optional).\n\n"
                                      "Options:\n"
                                      "(c)    -u|-d          Test %s OR %s as client\n"
                                      "       -4             Use only IPv4 address family (AF_INET)\n"
                                      "       -6             Use only IPv6 address family (AF_INET6)\n"
                                      "(c)    -C cnt[-max]   Multi-connection count [Default %d per server]\n"
                                      "(s)    -x             Execute server as background (daemon) process\n"
                                      "(s)    -1             Server exits after one test execution\n"
                                      "(e)    -e             Disable suppression of socket (send/receive) errors\n",
                                      SOFTWARE_TITLE, argv[0], USTEST_TEXT, DSTEST_TEXT, DEF_MC_COUNT);
                        var = write(fd, scratch, var);
                        var = sprintf(scratch,
                                      "       -v             Enable verbose output messaging\n"
                                      "       -s             Summary/Max output only (no sub-interval output)\n"
                                      "       -f format      JSON output (json, jsonb [brief], jsonf [formatted])\n"
                                      "(j)    -j             Disable jumbo datagram sizes above 1 Gbps\n"
                                      "       -T             Use datagram sizes for traditional (1500 byte) MTU\n"
                                      "       -D             Enable debug output messaging (requires '-v')\n"
                                      "(m)    -X             Randomize datagram payload (else zeroes)\n"
                                      "       -S             Show server sending rate table and exit\n"
                                      "(o)    -O [+]file     Output (export) file of received load metadata\n"
                                      "       -B mbps        Max bandwidth required by client OR available to server\n"
                                      "       -r             Display loss ratio instead of delivered percentage\n"
                                      "(c,b)  -i [-]count    Display bimodal maxima (specify initial sub-intervals)\n"
                                      "(c)    -o             Use One-Way Delay instead of RTT for delay variation\n"
                                      "(m,v)  -m value       Packet marking octet (DSCP+ECN) [Default %d]\n",
                                      DEF_DSCPECN_BYTE);
                        var = write(fd, scratch, var);
                        var = sprintf(scratch,
                                      "(c)    -R             Include Out-of-Order/Duplicate datagrams\n"
                                      "       -a key         Authentication key (%d characters max)\n"
                                      "(c)    -y keyid       Key ID used with authentication key [Default %d]\n"
                                      "       -K file        Key file containing authentication keys\n"
                                      "(s)    -G file        Periodic server performance statistics (JSON)\n"
                                      "       -n             No adjustment to sequence numbers from backpressure\n"
                                      "(m,i)  -I [%c]index    Index of sending rate (see '-S') [Default %c0 = <Auto>]\n"
                                      "(m)    -t time        Test interval time in seconds [Default %d, Max %d]\n"
                                      "(c)    -P period      Sub-interval period in ms [Default %d]\n"
                                      "       -p port        Default port number used for control [Default %d]\n"
                                      "(c)    -A algo        Rate adjustment algorithm (%s - %s) [Default %s]\n"
                                      "       -b buffer      Socket buffer request size (SO_SNDBUF/SO_RCVBUF)\n",
                                      AUTH_KEY_SIZE, DEF_KEY_ID, SRIDX_ISSTART_PREFIX, SRIDX_ISSTART_PREFIX, DEF_TESTINT_TIME,
                                      MAX_TESTINT_TIME, DEF_SUBINT_PERIOD, DEF_CONTROL_PORT, rateAdjAlgo[CHTA_RA_ALGO_MIN],
                                      rateAdjAlgo[CHTA_RA_ALGO_MAX], rateAdjAlgo[DEF_RA_ALGO]);
                        var = write(fd, scratch, var);
                        var = sprintf(scratch,
                                      "(c)    -L delvar      Low delay variation threshold in ms [Default %d]\n"
                                      "(c)    -U delvar      Upper delay variation threshold in ms [Default %d]\n"
                                      "(c)    -F interval    Status feedback/trial interval in ms [Default %d]\n"
                                      "(c)    -c thresh      Congestion slow adjustment threshold [Default %d]\n"
                                      "(c)    -h delta       High-speed (row adjustment) delta [Default %d]\n"
                                      "(c)    -q seqerr      Sequence error threshold [Default %d]\n"
                                      "(c,E)  -E [+]intf[,]  Show local interface traffic rate (ex. eth0)\n"
                                      "(c)    -M             Use local interface rate to determine maximum\n"
                                      "(s)    -l logfile     Log file name when executing as daemon\n"
                                      "(s)    -k logsize     Log file maximum size in KBytes [Default %d]\n"
                                      "(c,z)  -Z thresh      ECN CE threshold (%d - %d) [(threshold-1)/%d]\n\n"
                                      "Parameters:\n"
                                      "   server[:<port>]  Hostname/IP of server OR local interface IP if server\n"
                                      "                    - Optional port number overrides configured control port\n"
                                      "                    - Format for IPv6 address w/port number = '[<IPv6>]:<port>'\n",
                                      DEF_LOW_THRESH, DEF_UPPER_THRESH, DEF_TRIAL_INT, DEF_SLOW_ADJ_TH, DEF_HS_DELTA,
                                      DEF_SEQ_ERR_TH, DEF_LOGFILE_MAX, MIN_ECN_CE_TH, MAX_ECN_CE_TH, MAX_ECN_CE_TH);
                        var = write(fd, scratch, var);
                        // Calculate CE threshold as percentage
                        double dvar = ((double) MIN_ECN_CE_TH * 100.0) / (double) MAX_ECN_CE_TH;
                        //
                        var = sprintf(scratch,
                                      "Notes:\n"
                                      "(c) = Used only by client.\n"
                                      "(s) = Used only by server.\n"
                                      "(e) = Suppressed due to expected errors with overloaded network interfaces.\n"
                                      "(j) = Datagram sizes that would result in jumbo frames if available.\n"
                                      "(m) = Used as a request by the client or a maximum by the server. Client\n"
                                      "      requests that exceed server maximum are automatically coerced down.\n"
                                      "(v) = Values can be specified as decimal (0 - 255) or hex (0x00 - 0xff).\n"
                                      "(i) = Static OR starting (with '%c' prefix) sending rate index.\n"
                                      "(o) = Prefix '+' exports all metadata (not just RTT entries).\n"
                                      "(b) = Prefix '-' suppresses rate adjustments during initial mode.\n"
                                      "(z) = CE thresholds trigger at >0%%, >%0.1f%%, >%0.1f%%,... >%0.1f%%.\n"
                                      "(E) = Prefix '+' also binds socket to specified interface.\n"
                                      "      Suffix ',' also shows traffic rate in alternate direction.\n",
                                      SRIDX_ISSTART_PREFIX, dvar, dvar * 2.0, dvar * (double) (MAX_ECN_CE_TH - 1));
                        var = write(fd, scratch, var);
                        return ERROR_CONF_GENERIC;
                }
        }

        //
        // Validate remaining parameters
        //
        if (!repo.isServer && conf.isDaemon) {
                var = sprintf(scratch, "ERROR: Execution as daemon only valid in server mode\n");
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        }
        if ((conf.logFile != NULL) && !conf.isDaemon) {
                var = sprintf(scratch, "ERROR: Log file only supported when executing as daemon\n");
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        }
        if (!conf.verbose && conf.debug) {
                var = sprintf(scratch, "ERROR: Debug only available when used with verbose\n");
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        }
        if (conf.verbose && conf.jsonOutput) {
                var = sprintf(scratch, "ERROR: Verbose not available with JSON output format option\n");
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        }
        if (conf.subIntPeriod > conf.testIntTime * MSECINSEC) {
                var = sprintf(scratch, "ERROR: Sub-interval period is greater than test interval time\n");
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        }
        if (conf.subIntPeriod < conf.trialInt * 2) {
                var = sprintf(scratch, "ERROR: Sub-interval period must be at least 2x status feedback/trial interval\n");
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        }
        if (conf.subIntPeriod % conf.trialInt != 0) {
                var = sprintf(scratch, "ERROR: Sub-interval period must be a multiple of status feedback/trial interval\n");
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        }
        if (conf.lowThresh > conf.upperThresh) {
                var = sprintf(scratch, "ERROR: Low delay variation threshold > upper delay variation threshold\n");
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        }
        if (conf.bimodalCount >= (conf.testIntTime * MSECINSEC) / conf.subIntPeriod) {
                var = sprintf(scratch, "ERROR: Bimodal count must be less than total sub-intervals\n");
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        }
        if (conf.intfForMax && *conf.intfName == '\0') {
                var = sprintf(scratch, "ERROR: Maximum from local interface requires local interface option\n");
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        }
        if (conf.minConnCount > conf.maxConnCount) {
                var = sprintf(scratch, "ERROR: Minimum connection count > maximum connection count\n");
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        }
        if (!repo.isServer && (*conf.authKey != '\0' && conf.keyFile != NULL)) {
                var = sprintf(scratch, "ERROR: Authentication key and key file are mutually exclusive\n");
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        }
        if (conf.keyId != DEF_KEY_ID && (*conf.authKey == '\0' && conf.keyFile == NULL)) {
                var = sprintf(scratch, "ERROR: Authentication key ID requires authentication key or key file\n");
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        }
        var = IPTOS_ECN(conf.dscpEcn);
        if (conf.ecnCEThresh != DEF_ECN_CE_TH && var != IPTOS_ECN_ECT0 && var != IPTOS_ECN_ECT1) {
                var = sprintf(scratch, "ERROR: Packet marking octet must set ECN bits to ECT(0)/Classic [10] or ECT(1)/L4S [01]\n");
                var = write(fd, scratch, var);
                return ERROR_CONF_GENERIC;
        }
        if (conf.minConnCount == DEF_MC_COUNT && conf.maxConnCount == DEF_MC_COUNT) {
                // If connection counts not specified bump default to cover provided servers
                if (repo.serverCount > DEF_MC_COUNT)
                        conf.minConnCount = conf.maxConnCount = repo.serverCount;
        }
        return -1;
}
//----------------------------------------------------------------------------
//
// Check parameter range
//
// Populate scratch buffer and return length on error
//
int param_error(int param, int min, int max) {
        int var = 0;

        if ((param < min) || (param > max)) {
                var = sprintf(scratch, "ERROR: Parameter <%d> out-of-range (%d-%d)\n", param, min, max);
        }
        return var;
}
//----------------------------------------------------------------------------
//
// Read and process key file
//
int read_keyfile(int fd) {
        int i, var, value, line, status = -1;
        FILE *f;
        char *lbuffer, localbuffer[STRING_SIZE];
        char *tokens[KEY_ENTRY_FIELDS], *endptr, *saveptr = NULL;

        //
        // Open file
        //
        if ((f = fopen(conf.keyFile, "r")) == NULL) {
                var = sprintf(scratch, "FOPEN ERROR: <%.*s> %s\n", NAME_MAX, conf.keyFile, strerror(errno));
                var = write(fd, scratch, var);
                return ERROR_CONF_KEYFILE;
        }

        //
        // Process entries
        //
        line = 0;
        while (fgets(localbuffer, STRING_SIZE, f) != NULL) {
                line++;
                lbuffer = localbuffer;
                while (*lbuffer) {
                        // Skip blank lines and ignore comments
                        if ((*lbuffer == '\r') || (*lbuffer == '\n') || (*lbuffer == '#')) {
                                *lbuffer = '\0';
                                break;
                        }
                        lbuffer++;
                }
                if (*localbuffer == '\0')
                        continue;

                //
                // Break CSV line into tokens and check field count (ignore all tabs and spaces)
                // Expecting: <keyid>,<key> [#<comment>]
                //
                lbuffer = localbuffer;
                for (i = 0; i < KEY_ENTRY_FIELDS; i++) {
                        if ((tokens[i] = strtok_r(lbuffer, ", \t", &saveptr)) == NULL)
                                break;
                        lbuffer = NULL;
                }
                if (i == 0)
                        continue;
                if (i < KEY_ENTRY_FIELDS) {
                        var    = sprintf(scratch, "ERROR: Key file entry has insufficient field count (line %d)\n", line);
                        var    = write(fd, scratch, var);
                        status = ERROR_CONF_KEYFILE;
                        break;
                }

                //
                // Validate attributes of key entry
                //
                endptr = NULL;
                value  = (int) strtol(tokens[0], &endptr, 0);
                if (*endptr != '\0') {
                        var    = sprintf(scratch, "ERROR: Key file entry has invalid numeric ID (line %d)\n", line);
                        var    = write(fd, scratch, var);
                        status = ERROR_CONF_KEYFILE;
                        break;
                }
                if (value < MIN_KEY_ID || value > MAX_KEY_ID) {
                        var    = sprintf(scratch, "ERROR: Key file entry has out-of-range ID (line %d)\n", line);
                        var    = write(fd, scratch, var);
                        status = ERROR_CONF_KEYFILE;
                        break;
                }
                for (i = 0; i < repo.keyCount; i++) {
                        if (repo.key[i].id == value) {
                                var = sprintf(scratch, "ERROR: Key file entry has duplicate ID (line %d)\n", line);
                                var = write(fd, scratch, var);
                                break;
                        }
                }
                if (i < repo.keyCount) {
                        status = ERROR_CONF_KEYFILE;
                        break;
                }
                if (strlen(tokens[1]) > AUTH_KEY_SIZE) {
                        var    = sprintf(scratch, "ERROR: Key file entry has oversized key (line %d)\n", line);
                        var    = write(fd, scratch, var);
                        status = ERROR_CONF_KEYFILE;
                        break;
                }
                if (repo.keyCount >= MAX_KEY_ENTRIES) {
                        var    = sprintf(scratch, "ERROR: Key file entry count exceeds maximum (line %d)\n", line);
                        var    = write(fd, scratch, var);
                        status = ERROR_CONF_KEYFILE;
                        break;
                }

                //
                // Store key entry
                //
                i              = repo.keyCount++;
                repo.key[i].id = value;
                strncpy(repo.key[i].key, tokens[1], AUTH_KEY_SIZE + 1);
                repo.key[i].key[AUTH_KEY_SIZE] = '\0';

                //
                // If client, and key ID matches the one from the command-line (or the default), save the index
                //
                if (!repo.isServer) {
                        if (conf.keyId == repo.key[i].id)
                                repo.keyIndex = i;
                }
        }

        //
        // Verify keys found and do additional processing if client
        //
        if (status == -1) {
                if (repo.keyCount == 0) {
                        var    = sprintf(scratch, "ERROR: No authentication keys found in key file\n");
                        var    = write(fd, scratch, var);
                        status = ERROR_CONF_KEYFILE;

                } else if (!repo.isServer) {
                        //
                        // If only one key in key file, and no explicit key ID from command-line, use that key
                        //
                        if (repo.keyCount == 1 && conf.keyId == DEF_KEY_ID) {
                                conf.keyId    = repo.key[0].id; // Set configured key ID to only key available
                                repo.keyIndex = 0;              // Set key index to first/only entry
                        }
                        //
                        // Verify that a valid key ID was found in the key file
                        //
                        if (repo.keyIndex == -1) {
                                var    = sprintf(scratch, "ERROR: Authentication key ID (%d) not found in key file\n", conf.keyId);
                                var    = write(fd, scratch, var);
                                status = ERROR_CONF_KEYFILE;
                        }
                }
        }

        //
        // Close file
        //
        fclose(f);
        return status;
}
//----------------------------------------------------------------------------
//
// Finish server processing of client connection
//
int server_finish(int connindex) {
        register struct connection *c = &conn[connindex];
        int var;
        struct perfStatsCounters *psC = &repo.psCounters;

        if (!c->connected)
                psC->timeoutAwaitingAct++;

        var = 0;
        if (conf.maxBandwidth > 0) {
                // Adjust current upstream/downstream bandwidth
                if (c->testType == TEST_TYPE_US) {
                        if ((repo.usBandwidth -= c->maxBandwidth) < 0)
                                repo.usBandwidth = 0;
                } else {
                        if ((repo.dsBandwidth -= c->maxBandwidth) < 0)
                                repo.dsBandwidth = 0;
                }
                if (conf.verbose) {
                        var = sprintf(scratch, "[%d]End time reached (New USBW: %d, DSBW: %d)\n", connindex, repo.usBandwidth,
                                      repo.dsBandwidth);
                        send_proc(monConn, scratch, var);
                }
        }
        return var;
}
//----------------------------------------------------------------------------
//
// Finish JSON processing and output
//
int json_finish() {
        int var;
        char *json_string = NULL;

        //
        // Add final items to output object and add it to top-level object
        //
        if (json_output) {
                create_timestamp(&repo.systemClock, TRUE);
                cJSON_AddStringToObject(json_output, "EOMTime", scratch);
                //
                if (repo.endTimeStatus == STATUS_SUCCESS) {
                        cJSON_AddStringToObject(json_output, "Status", "Complete");
                } else {
                        cJSON_AddStringToObject(json_output, "Status", "Error_Other");
                }
                cJSON_AddItemToObject(json_top, "Output", json_output);
        }

        //
        // Add error information to top-level object
        //
        cJSON_AddNumberToObject(json_top, "ErrorStatus", repo.endTimeStatus);
        cJSON_AddStringToObject(json_top, "ErrorMessage", json_errbuf);
        cJSON_AddStringToObject(json_top, "ErrorMessage2", json_errbuf2);

        //
        // Convert JSON Object to string and output
        //
        // NOTE: When stdout is not redirected to a file, JSON may appear clipped due to non-blocking console writes
        //
        json_string     = cJSON_PrintBuffered(json_top, 32768, conf.jsonFormatted); // Size covers likely default test options
        var             = strlen(json_string);
        conf.jsonOutput = FALSE; // IMPORTANT: Disable JSON formatting prior to final send_proc() call
        send_proc(errConn, json_string, var);
        send_proc(errConn, "\n", 1);
        //
        free(json_string);
        cJSON_Delete(json_top);

        return repo.endTimeStatus;
}
//----------------------------------------------------------------------------
//
// Process performance statistics file
//
// Populate scratch buffer and return length on error
//
int proc_pstats_file(int connindex, BOOL init) {
        register struct connection *c = &conn[connindex];
        time_t ttime;
        struct timespec tspecvar;
        char fname[STRING_SIZE];

        //
        // Set next file write expiry time
        //
        repo.psFileTime    = repo.systemClock.tv_sec + STATS_FILE_INT;
        repo.psRecordCount = 0; // Reset record count

        //
        // Replace date/time conversion specifications in file name with current values
        //
        ttime = (repo.systemClock.tv_sec / STATS_FILE_INT) * STATS_FILE_INT; // Truncate to file interval
        if (strftime(scratch, STRING_SIZE, conf.psFile, localtime(&ttime)) == 0) {
                return sprintf(scratch, "ERROR: Performance statistics file name length exceeds maximum\n");
        }

        //
        // Create temporary file name used while open for writing
        //
        strcpy(fname, scratch);
        strcat(fname, ".tmp");

        //
        // Open file (clear JSON buffer if failure)
        //
        if ((repo.psFilePtr = fopen(fname, "w")) == NULL) {
                if (!init) {
                        repo.psBufSize = 0;
                        *repo.psBuffer = '\0';
                }
                return sprintf(scratch, "FOPEN ERROR: <%.*s> %s\n", NAME_MAX, fname, strerror(errno));
        }

        //
        // If initializing...
        //
        if (init) {
                //
                // Close and remove temp file now that access is confirmed
                //
                fclose(repo.psFilePtr);
                remove(fname);
                //
                // Randomize file writes to reduce I/O sync (for running alongside many instances)
                //
                repo.psFileTime -= getuniform(0, STATS_FILE_INT - STATS_RECORD_INT);
                //
                // Start interval timer for processing global maximums
                //
                tspecvar.tv_sec  = 0;
                tspecvar.tv_nsec = STATS_GMAX_TIMER * NSECINMSEC;
                tspecplus(&repo.systemClock, &tspecvar, &c->timer1Thresh);
                c->timer1Action = &proc_pstats_max;
                //
                // Start interval timer for processing records
                //
                tspecvar.tv_sec  = STATS_RECORD_INT;
                tspecvar.tv_nsec = 0;
                tspecplus(&repo.systemClock, &tspecvar, &c->timer2Thresh);
                c->timer2Action = &proc_pstats_rec;
                //
                // Save time for initial record
                //
                tspeccpy(&repo.psRecordTime, &repo.systemClock);
                //
                // Allocate JSON output buffer
                //
                repo.psBuffer  = malloc(STATS_BUFFER_SIZE);
                repo.psBufSize = 0;
                *repo.psBuffer = '\0';

                return 0;
        }

        //
        // Write JSON buffer to temp file and close it
        //
        fputs(repo.psBuffer, repo.psFilePtr);
        fclose(repo.psFilePtr);

        //
        // Rename temp file to original name and clear JSON buffer
        //
        rename(fname, scratch);
        repo.psBufSize = 0;
        *repo.psBuffer = '\0';

        return 0;
}
//----------------------------------------------------------------------------
//
// Process performance statistics for global maximums
//
int proc_pstats_max(int connindex) {
        register struct connection *c = &conn[connindex];
        int var;
        struct timespec tspecvar;
        struct perfStatsMaximums *psM = &repo.psMaximums;

        //
        // Reset interval timer
        //
        tspecvar.tv_sec  = 0;
        tspecvar.tv_nsec = STATS_GMAX_TIMER * NSECINMSEC;
        tspecplus(&repo.systemClock, &tspecvar, &c->timer1Thresh);

        //
        // Check current maximums
        //
        if ((unsigned int) (var = repo.maxConnIndex - repo.idleConnIndex) > psM->connCount)
                psM->connCount = (unsigned int) var;
        if ((unsigned int) repo.usBandwidth > psM->usBandwidth)
                psM->usBandwidth = (unsigned int) repo.usBandwidth;
        if ((unsigned int) repo.dsBandwidth > psM->dsBandwidth)
                psM->dsBandwidth = (unsigned int) repo.dsBandwidth;

        return 0;
}
//----------------------------------------------------------------------------
//
// Process performance statistics record
//
// When acting as a server write JSON directly to avoid additional overhead
// and memory allocation churn of JSON library
//
int proc_pstats_rec(int connindex) {
        register struct connection *c = &conn[connindex];
        int i, var;
        BOOL bvar;
        double dvar, delta;
        struct timespec tspecvar;
        char *pvar, *booltext[2] = {"false", "true"};
        struct perfStatsCounters *psC = &repo.psCounters;
        struct perfStatsMaximums *psM = &repo.psMaximums;
        struct perfStatsAverages *psA = &repo.psAverages;

        //
        // Reset interval timer
        //
        tspecvar.tv_sec  = STATS_RECORD_INT;
        tspecvar.tv_nsec = 0;
        tspecplus(&repo.systemClock, &tspecvar, &c->timer2Thresh);

        //
        // Do initialization on first record
        //
        i = repo.psBufSize; // Obtain saved buffer size
        if (repo.psRecordCount == 0) {
                //
                // Add static header information
                //
                repo.psBuffer[i++] = '{';
                repo.psBuffer[i++] = '\n';
                if ((pvar = repo.server[0].name) == NULL)
                        pvar = "";
                i += sprintf(&repo.psBuffer[i], "\"host_name\": \"%s\",\n", pvar);
                i += sprintf(&repo.psBuffer[i], "\"host_ip_address\": \"%s\",\n", repo.server[0].ip);
                i += sprintf(&repo.psBuffer[i], "\"control_port\": %d,\n", repo.server[0].port);
                i += sprintf(&repo.psBuffer[i], "\"process_id\": %d,\n", getpid());
                i += sprintf(&repo.psBuffer[i], "\"software_version\": \"%s\",\n", SOFTWARE_VER);
                i += sprintf(&repo.psBuffer[i], "\"protocol_version\": %d,\n", PROTOCOL_VER);
                i += sprintf(&repo.psBuffer[i], "\"schema_version\": %.1f,\n", STATS_SCHEMA_VER);
                i += sprintf(&repo.psBuffer[i], "\"jumbo_datagrams\": %s,\n", booltext[conf.jumboStatus]);
                i += sprintf(&repo.psBuffer[i], "\"traditional_mtu\": %s,\n", booltext[conf.traditionalMTU]);
                bvar = FALSE;
#ifdef HAVE_GSO
                bvar = TRUE;
#endif
                i += sprintf(&repo.psBuffer[i], "\"gso_enabled\": %s,\n", booltext[bvar]);
                i += sprintf(&repo.psBuffer[i], "\"max_connections\": %d,\n", conf.maxConnections - repo.idleConnIndex - 1);
                i += sprintf(&repo.psBuffer[i], "\"max_bandwidth\": %d,\n", conf.maxBandwidth);

                //
                // Add start time info for file
                //
                i += sprintf(&repo.psBuffer[i], "\"start_timestamp\": %ld.%06ld,\n", repo.psRecordTime.tv_sec,
                             repo.psRecordTime.tv_nsec / NSECINUSEC);
                create_timestamp(&repo.psRecordTime, FALSE);
                i += sprintf(&repo.psBuffer[i], "\"start_datetime\": \"%s\",\n", scratch);

                //
                // Start arrary of records
                //
                i += sprintf(&repo.psBuffer[i], "\"data_records\": [");
        } else {
                //
                // Introduce next array element
                //
                repo.psBuffer[i++] = ',';
                repo.psBuffer[i++] = ' ';
        }

        //
        // Add start time info for this record
        //
        repo.psBuffer[i++] = '{';
        repo.psBuffer[i++] = '\n';
        i += sprintf(&repo.psBuffer[i], "\t\"start_timestamp\": %ld.%06ld,\n", repo.psRecordTime.tv_sec,
                     repo.psRecordTime.tv_nsec / NSECINUSEC);
        create_timestamp(&repo.psRecordTime, FALSE);
        i += sprintf(&repo.psBuffer[i], "\t\"start_datetime\": \"%s\",\n", scratch);

        //
        // Add maximums for this record
        //
        i += sprintf(&repo.psBuffer[i], "\t\"maximum\": {\n");
        //
        i += sprintf(&repo.psBuffer[i], "\t\t\"allocated\": {\n");
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"connection_count\": %u,\n", psM->connCount);
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"downstream_bandwidth\": %u,\n", psM->dsBandwidth);
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"upstream_bandwidth\": %u\n", psM->usBandwidth);
        //----------------------------------------------------------------------
        i += sprintf(&repo.psBuffer[i], "\t\t},\n\t\t\"system\": {\n");
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"tx_overrun_size\": %u,\n", psM->txOverrunSize);
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"tx_burst_size\": %u,\n", psM->txBurstSize);
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"rx_burst_size\": %u,\n", psM->rxBurstSize);
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"fd_ready_size\": %u,\n", psM->fdReadySize);
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"timer_coalesce_size\": %u\n", psM->timCoalesceSize);
        i += sprintf(&repo.psBuffer[i], "\t\t}\n");
        //
        i += sprintf(&repo.psBuffer[i], "\t},\n");
        memset(&repo.psMaximums, 0, sizeof(struct perfStatsMaximums));

        //
        // Calculate time delta since last record for averaging
        //
        tspecminus(&repo.systemClock, &repo.psRecordTime, &tspecvar);
        delta = (double) tspecmsec(&tspecvar);

        //
        // Add averages for this record
        //
        i += sprintf(&repo.psBuffer[i], "\t\"average\": {\n");
        //
        i += sprintf(&repo.psBuffer[i], "\t\t\"queued\": {\n");
        dvar = ((double) psA->qdBytes * 8.0) / delta / MSECINSEC;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"tx_ip_rate_mbps\": %.2f,\n", dvar);
        dvar = ((double) psA->qdDatagrams * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"tx_datagram_rate\": %.2f\n", dvar);
        //----------------------------------------------------------------------
        i += sprintf(&repo.psBuffer[i], "\t\t},\n\t\t\"delivered\": {\n");
        dvar = ((double) psA->txBytes * 8.0) / delta / MSECINSEC;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"tx_ip_rate_mbps\": %.2f,\n", dvar);
        dvar = ((double) psA->txDatagrams * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"tx_datagram_rate\": %.2f,\n", dvar);
        dvar = ((double) psA->txSeqErrLoss * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"tx_loss_rate\": %.2f,\n", dvar);
        dvar = ((double) psA->txSeqErrOooDup * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"tx_ooo_dup_rate\": %.2f,\n", dvar);
        dvar = ((double) psA->rxBytes * 8.0) / delta / MSECINSEC;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"rx_ip_rate_mbps\": %.2f,\n", dvar);
        dvar = ((double) psA->rxDatagrams * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"rx_datagram_rate\": %.2f,\n", dvar);
        dvar = ((double) psA->rxSeqErrLoss * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"rx_loss_rate\": %.2f,\n", dvar);
        dvar = ((double) psA->rxSeqErrOooDup * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"rx_ooo_dup_rate\": %.2f\n", dvar);
        //----------------------------------------------------------------------
        i += sprintf(&repo.psBuffer[i], "\t\t},\n\t\t\"system\": {\n");
        dvar = ((double) psA->txOverrunCount * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"tx_overrun_rate\": %.2f,\n", dvar);
        dvar = 0;
        if (psA->txOverrunCount > 0)
                dvar = (double) psA->txOverrunTotal / (double) psA->txOverrunCount;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"tx_overrun_size\": %.2f,\n", dvar);
        dvar = ((double) psA->txBurstCount * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"tx_burst_rate\": %.2f,\n", dvar);
        dvar = 0;
        if (psA->txBurstCount > 0)
                dvar = (double) psA->txBurstTotal / (double) psA->txBurstCount;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"tx_burst_size\": %.2f,\n", dvar);
        dvar = ((double) psA->rxBurstCount * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"rx_burst_rate\": %.2f,\n", dvar);
        dvar = 0;
        if (psA->rxBurstCount > 0)
                dvar = (double) psA->rxBurstTotal / (double) psA->rxBurstCount;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"rx_burst_size\": %.2f,\n", dvar);
        dvar = ((double) psA->fdReadyCount * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"fd_ready_rate\": %.2f,\n", dvar);
        dvar = 0;
        if (psA->fdReadyCount > 0)
                dvar = (double) psA->fdReadyTotal / (double) psA->fdReadyCount;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"fd_ready_size\": %.2f,\n", dvar);
        dvar = ((double) psA->timCoalesceCount * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"timer_coalesce_rate\": %.2f,\n", dvar);
        dvar = 0;
        if (psA->timCoalesceCount > 0)
                dvar = (double) psA->timCoalesceTotal / (double) psA->timCoalesceCount;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"timer_coalesce_size\": %.2f\n", dvar);
        //----------------------------------------------------------------------
        i += sprintf(&repo.psBuffer[i], "\t\t},\n\t\t\"status\": {\n");
        dvar = ((double) psA->txStatusMsgs * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"tx_message_rate\": %.2f,\n", dvar);
        dvar = ((double) psA->rxStatusMsgs * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"rx_message_rate\": %.2f,\n", dvar);
        dvar = ((double) psA->locStatusLoss * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"loc_message_loss_rate\": %.2f,\n", dvar);
        dvar = ((double) psA->remStatusLoss * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"rem_message_loss_rate\": %.2f,\n", dvar);
        dvar = ((double) psA->locTrafficStop * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"loc_traffic_stop_rate\": %.2f,\n", dvar);
        dvar = ((double) psA->remTrafficStop * MSECINSEC) / delta;
        i += sprintf(&repo.psBuffer[i], "\t\t\t\"rem_traffic_stop_rate\": %.2f\n", dvar);
        i += sprintf(&repo.psBuffer[i], "\t\t}\n");
        //
        i += sprintf(&repo.psBuffer[i], "\t},\n");
        memset(&repo.psAverages, 0, sizeof(struct perfStatsAverages));

        //
        // Add end time info for this record
        //
        i += sprintf(&repo.psBuffer[i], "\t\"end_timestamp\": %ld.%06ld,\n", repo.systemClock.tv_sec,
                     repo.systemClock.tv_nsec / NSECINUSEC);
        create_timestamp(&repo.systemClock, FALSE);
        i += sprintf(&repo.psBuffer[i], "\t\"end_datetime\": \"%s\"\n", scratch);
        repo.psBuffer[i++] = '}';

        //
        // Finalize record processing
        //
        repo.psBufSize = i;   // Restore saved buffer size for next record
        repo.psRecordCount++; // Increment record count
        tspeccpy(&repo.psRecordTime, &repo.systemClock);

        //
        // Finalize performance statistics file if file time exceeded
        //
        if (repo.systemClock.tv_sec >= repo.psFileTime) {
                //
                // End arrary of records and add record count
                //
                repo.psBuffer[i++] = ']';
                repo.psBuffer[i++] = ',';
                repo.psBuffer[i++] = '\n';
                i += sprintf(&repo.psBuffer[i], "\"data_record_count\": %d,\n", repo.psRecordCount);

                //
                // Add counters
                //
                i += sprintf(&repo.psBuffer[i], "\"counters\": {\n");
                //
                i += sprintf(&repo.psBuffer[i], "\t\"setup\": {\n");
                i += sprintf(&repo.psBuffer[i], "\t\t\"requests_received\": %u,\n", psC->setupRequestCnt);
                i += sprintf(&repo.psBuffer[i], "\t\t\"accepts_sent\": %u,\n", psC->setupAcceptCnt);
                i += sprintf(&repo.psBuffer[i], "\t\t\"rejects_sent\": %u,\n", psC->setupRejectCnt);
                i += sprintf(&repo.psBuffer[i], "\t\t\"invalid_protocol_ver\": %u,\n", psC->invalidProtocolVer);
                i += sprintf(&repo.psBuffer[i], "\t\t\"invalid_setup_option\": %u,\n", psC->invalidSetupOption);
                i += sprintf(&repo.psBuffer[i], "\t\t\"bandwidth_exceeded\": %u,\n", psC->bandwidthExceeded);
                i += sprintf(&repo.psBuffer[i], "\t\t\"connection_create_fail\": %u,\n", psC->connCreateFail);
                i += sprintf(&repo.psBuffer[i], "\t\t\"legacy_protocol_ver\": %u\n", psC->legacyProtocolVer);
                //----------------------------------------------------------------------
                i += sprintf(&repo.psBuffer[i], "\t},\n\t\"activation\": {\n");
                i += sprintf(&repo.psBuffer[i], "\t\t\"timeout_waiting\": %u,\n", psC->timeoutAwaitingAct);
                i += sprintf(&repo.psBuffer[i], "\t\t\"requests_received\": %u,\n", psC->actRequestCnt);
                i += sprintf(&repo.psBuffer[i], "\t\t\"accepts_sent\": %u,\n", psC->actAcceptCnt);
                i += sprintf(&repo.psBuffer[i], "\t\t\"rejects_sent\": %u,\n", psC->actRejectCnt);
                i += sprintf(&repo.psBuffer[i], "\t\t\"bad_parameter\": %u\n", psC->badActParameter);
                //----------------------------------------------------------------------
                i += sprintf(&repo.psBuffer[i], "\t},\n\t\"control\": {\n");
                i += sprintf(&repo.psBuffer[i], "\t\t\"invalid_size\": %u,\n", psC->ctrlInvalidSize);
                i += sprintf(&repo.psBuffer[i], "\t\t\"invalid_format\": %u,\n", psC->ctrlInvalidFormat);
                i += sprintf(&repo.psBuffer[i], "\t\t\"invalid_checksum\": %u,\n", psC->ctrlInvalidChksum);
                i += sprintf(&repo.psBuffer[i], "\t\t\"auth_failure\": %u,\n", psC->ctrlAuthFailure);
                i += sprintf(&repo.psBuffer[i], "\t\t\"bad_auth_time\": %u\n", psC->ctrlBadAuthTime);
                //----------------------------------------------------------------------
                i += sprintf(&repo.psBuffer[i], "\t},\n\t\"data\": {\n");
                i += sprintf(&repo.psBuffer[i], "\t\t\"load_invalid_size\": %u,\n", psC->loadInvalidSize);
                i += sprintf(&repo.psBuffer[i], "\t\t\"load_invalid_format\": %u,\n", psC->loadInvalidFormat);
                i += sprintf(&repo.psBuffer[i], "\t\t\"load_invalid_checksum\": %u,\n", psC->loadInvalidChksum);
                i += sprintf(&repo.psBuffer[i], "\t\t\"status_invalid_size\": %u,\n", psC->statusInvalidSize);
                i += sprintf(&repo.psBuffer[i], "\t\t\"status_invalid_format\": %u,\n", psC->statusInvalidFormat);
                i += sprintf(&repo.psBuffer[i], "\t\t\"status_invalid_checksum\": %u\n", psC->statusInvalidChksum);
                i += sprintf(&repo.psBuffer[i], "\t}\n");
                //
                i += sprintf(&repo.psBuffer[i], "},\n");

                //
                // Add end time info for file
                //
                tspecminus(&repo.systemClock, &repo.startTime, &tspecvar);
                i += sprintf(&repo.psBuffer[i], "\"process_uptime\": %ld,\n", tspecvar.tv_sec);
                //
                i += sprintf(&repo.psBuffer[i], "\"end_timestamp\": %ld.%06ld,\n", repo.systemClock.tv_sec,
                             repo.systemClock.tv_nsec / NSECINUSEC);
                create_timestamp(&repo.systemClock, FALSE);
                i += sprintf(&repo.psBuffer[i], "\"end_datetime\": \"%s\"\n", scratch);
                repo.psBuffer[i++] = '}';
                repo.psBuffer[i++] = '\n';
                repo.psBuffer[i++] = '\0'; // Terminate completed buffer

                //
                // Write to output file
                //
                repo.psBufSize = i; // Restore saved buffer size for completed buffer
                if ((var = proc_pstats_file(connindex, FALSE)) > 0) {
                        send_proc(errConn, scratch, var);
                        return 0;
                }
        }
        return 0;
}
//----------------------------------------------------------------------------
