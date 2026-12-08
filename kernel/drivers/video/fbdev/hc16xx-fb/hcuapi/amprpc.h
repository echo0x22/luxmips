/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_AMPRPC_H_
#define _HCUAPI_AMPRPC_H_
#if defined(__HCRTOS__) || defined(__KERNEL__)
#include <hcuapi/notifier.h>
#ifdef __HCRTOS__
#include <poll.h>
#include <nuttx/wqueue.h>
#else
#include <linux/poll.h>
#endif
enum RPC_DIR {
    RPC_CALL_M2S = 1,
    RPC_RET_M2S = 2,
    RPC_CALL_S2M = 3,
    RPC_RET_S2M = 4,
};
enum RPC_STATUS {
    RPC_STATUS_SETUP = 1,
    RPC_STATUS_DOING = 2,
    RPC_STATUS_RETURN = 3,
    RPC_STATUS_FINISHED = 4,
};
enum RPC_ID {
    RPC_OPEN = 4096,
    RPC_CLOSE = 4097,
    RPC_READ = 4098,
    RPC_WRITE = 4099,
    RPC_IOCTL = 4100,
    RPC_POLL = 4101,
    RPC_WORK_NOTIFIER_SETUP_PROXY = 4102,
    RPC_WORK_NOTIFIER_ONESHOT_SETUP_PROXY = 4103,
    RPC_WORK_NOTIFIER_TEARDOWN = 4104,
    RPC_WORK_NOTIFIER_WORKER = 4105,
    RPC_MMAP = 4106,
};
typedef struct 
{
  unsigned int dir;
  unsigned int id;
  unsigned int status;
  unsigned int priv;
} rpc_arg_t;
typedef struct 
{
  rpc_arg_t rpc;
  int ret;
  int flags;
  int mode;
  char buf[0];
} open_arg_t;
typedef struct 
{
  rpc_arg_t rpc;
  int ret;
  int fd;
} close_arg_t;
typedef struct 
{
  rpc_arg_t rpc;
  int ret;
  int fd;
  unsigned int nbytes;
  char buf[0];
} read_arg_t;
typedef struct 
{
  rpc_arg_t rpc;
  int ret;
  int fd;
  unsigned int nbytes;
  char buf[0];
} write_arg_t;
typedef struct 
{
  rpc_arg_t rpc;
  int ret;
  int fd;
  unsigned int cmd;
  unsigned int arg;
  unsigned int parg[0];
} ioctl_arg_t;
typedef struct 
{
  rpc_arg_t rpc;
  int ret;
  unsigned long int nfds;
  int timeout_msecs;
  struct pollfd fds[];
} poll_arg_t;
typedef struct 
{
  rpc_arg_t rpc;
  int ret;
  unsigned int evtype;
  worker2_t worker;
  void *arg;
  void *qualifier;
} work_notifier_setup_arg_t;
typedef struct 
{
  rpc_arg_t rpc;
  int ret;
  int key;
} work_notifier_teardown_arg_t;
typedef struct 
{
  rpc_arg_t rpc;
  void *ret;
  void *start;
  unsigned long length;
  int prot;
  int flags;
  int fd;
  long offset;
} mmap_arg_t;
typedef struct 
{
  rpc_arg_t rpc;
  worker2_t worker;
  void *arg;
  unsigned int evtype;
  unsigned long param;
  unsigned long pparam[0];
} notifier_worker_arg_t;
#ifdef __HCRTOS__
void notifier_worker_proxy(struct work_notifier_s *);
#else
int avp_close(int);
int avp_ioctl(int, unsigned int, unsigned long);
int avp_open(char *, int, int);
ssize_t avp_read(int, char *, size_t);
ssize_t avp_write(int, char *, size_t);
int avp_poll(struct pollfd *, unsigned int, int);
int avp_work_notifier_setup_proxy(unsigned int, worker2_t, void *);
int avp_work_notifier_setup_proxy2(unsigned int, worker2_t, void *, void *);
int avp_work_notifier_oneshot_setup_proxy(unsigned int, worker2_t, void *);
int avp_work_notifier_oneshot_setup_proxy2(unsigned int, worker2_t, void *, void *);
int avp_work_notifier_teardown(int);
void *avp_mmap(void *, size_t, int, int, int, long);
#endif
#endif
#endif
