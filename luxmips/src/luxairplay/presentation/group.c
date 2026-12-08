/* SPDX-License-Identifier: GPL-2.0-only */
/* Headless lifecycle and screen handoff for the Cast menu's AirPlay row. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <net/if.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum service { AUDIO, VIDEO, ANNOUNCE, MIRROR, SERVICES };
enum phase { WAIT, ASK, START, PLAY };
enum { ALL = (1 << SERVICES)-1, CLASSIC = (1<<VIDEO)|(1<<ANNOUNCE) };
static const char *const names[] = {"luxairplay","luxairvideo","luxairannounce","luxairmirror"};
static const char *const phases[] = {"waiting","ask","starting","playing"};
static struct { pid_t pid; long long retry; struct stat previous; } child[SERVICES];
static struct fields { char state[24], peer[96], pin[16]; pid_t pid; } mirror, audio;
static const char *library, *iface, *spool;
static char ip[INET_ADDRSTRLEN], mac[18], pin[5], ticket[65], sender[INET_ADDRSTRLEN];
static char previous_output[256], linebuf[192];
static int channel=-1, listening, mirror_ready, mirror_ack;
static volatile sig_atomic_t quit;
static void halt(int sig) { (void)sig; quit=1; }
static size_t line_used;
static enum phase classic;
static long long front_deadline;

static long long now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC,&t);
	return (long long)t.tv_sec*1000 + t.tv_nsec/1000000;
}
static const char *setting(const char *key,const char *fallback)
{
	const char *v=getenv(key);
	return v && *v ? v : fallback;
}
/* Keep only one digit in the private lifetime lock. Excluding this digit on
 * re-entry guarantees that the just-expired PIN can never open the next run. */
static int new_pin(int lock)
{
	char last;
	ssize_t n=pread(lock,&last,1,0);
	if (n<0) return 0;
	for (;;) {
		uint16_t r;
		ssize_t got=getrandom(&r,sizeof(r),0);
		if (got<0 && errno==EINTR) continue;
		if (got!=sizeof(r)) return 0;
		if (r>=60000) continue;
		snprintf(pin,sizeof(pin),"%04u",(unsigned)r%10000);
		if (n==1 && pin[3]==last) continue;
		return pwrite(lock,&pin[3],1,0)==1;
	}
}

static int wifi(char addr[INET_ADDRSTRLEN],char id[18])
{
	struct ifreq r={0};
	if (strlen(iface)>=sizeof(r.ifr_name)) return 0;
	strcpy(r.ifr_name,iface);
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
	if (fd<0) return 0;
	int ok=!ioctl(fd,SIOCGIFADDR,&r) &&
		inet_ntop(AF_INET,&((struct sockaddr_in *)&r.ifr_addr)->sin_addr,addr,INET_ADDRSTRLEN) &&
		!ioctl(fd,SIOCGIFHWADDR,&r);
	if (ok) {
		unsigned char *a=(unsigned char *)r.ifr_hwaddr.sa_data;
		/* A distinct, stable locally administered unicast identity for
		 * Classic MP4. The actual wlan0 address remains its transport. */
		snprintf(id,18,"%02X:%02X:%02X:%02X:%02X:%02X",(a[0]|2)&0xfe,a[1],a[2],
		         a[3]^'M',a[4]^'P',a[5]^'4');
	}
	close(fd);
	return ok;
}
static void copy_value(char *dst,size_t size,const char *v)
{
	size_t n=strnlen(v,size-1);
	for (size_t i=0;i<n;i++) dst[i]=(unsigned char)v[i]<32 || v[i]==127 ? ' ' : v[i];
	dst[n]=0;
}
/* A previous process may have died leaving a state file. Observe the atomic
 * replacement made after our own child was forked before accepting its state. */
static int read_state(const char *file,struct fields *f,struct stat *before)
{
	memset(f,0,sizeof(*f));
	int fd=open(file,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
	if (fd<0) return 0;
	struct stat st;
	if (fstat(fd,&st) || !S_ISREG(st.st_mode) || st.st_size>4096 ||
	    (before && (st.st_uid!=geteuid() || (st.st_mode&0077) ||
	     (before->st_ino==st.st_ino && before->st_dev==st.st_dev &&
	      before->st_ctim.tv_sec==st.st_ctim.tv_sec && before->st_ctim.tv_nsec==st.st_ctim.tv_nsec)))) {
		close(fd); return 0;
	}
	FILE *in=fdopen(fd,"r");
	if (!in) {close(fd); return 0;}
	char line[192];
	while (fgets(line,sizeof(line),in)) {
		char *end=strchr(line,'\n');
		if (!end) {fclose(in); return 0;}
		*end=0;
		if (!strncmp(line,"state=",6)) copy_value(f->state,sizeof(f->state),line+6);
		else if (!strncmp(line,"peer=",5)) copy_value(f->peer,sizeof(f->peer),line+5);
		else if (!strncmp(line,"pin=",4)) copy_value(f->pin,sizeof(f->pin),line+4);
		else if (!strncmp(line,"pid=",4) && strspn(line+4,"0123456789")==strlen(line+4))
			f->pid=(pid_t)strtol(line+4,NULL,10);
	}
	fclose(in);
	return f->state[0]!=0;
}
static int front_released(void)
{
	struct fields f;
	return read_state("luxmenu.front",&f,NULL) && !strcmp(f.state,"app") && f.pid==getpid();
}
static int publish(enum phase phase,const char *peer,const char *code)
{
	char data[sizeof(previous_output)],tmp[]=".luxairgroup.state.XXXXXX";
	int n=snprintf(data,sizeof(data),"state=%s\npeer=%s\npin=%s\n%s",phases[phase],peer,code,
	               mirror_ready ? "mirror=ready\n" : "");
	if (!strcmp(data,previous_output)) return 1;
	int fd=mkostemp(tmp,O_CLOEXEC);
	if (fd<0) return 0;
	int ok=write(fd,data,n)==n;
	if (close(fd) || !ok || rename(tmp,"luxairgroup.state")) {unlink(tmp); return 0;}
	strcpy(previous_output,data);
	return 1;
}
static int start(enum service which,char **args,int io)
{
	char exe[PATH_MAX];
	if (snprintf(exe,sizeof(exe),"%s/%s",library,names[which])>=(int)sizeof(exe) || access(exe,X_OK)) return 0;
	memset(&child[which].previous,0,sizeof(struct stat));
	if (which==MIRROR || which==AUDIO)
		lstat(which==MIRROR?"luxairmirror.state":"luxairplay.state",&child[which].previous);
	int secret=-1;
	if (which==AUDIO || which==MIRROR) {
		int fds[2];
		if (pipe2(fds,O_CLOEXEC)) return 0;
		char payload[5];
		memcpy(payload,pin,4);
		payload[4]='\n';
		int ok=write(fds[1],payload,sizeof(payload))==sizeof(payload);
		close(fds[1]);
		if (!ok) {close(fds[0]); return 0;}
		secret=fds[0];
	}
	pid_t parent=getpid(), pid=fork();
	if (!pid) {
		if (setpgid(0,0) || prctl(PR_SET_PDEATHSIG,SIGTERM) || getppid()!=parent) _exit(126);
		sigset_t empty;
		sigemptyset(&empty); sigprocmask(SIG_SETMASK,&empty,NULL);
		if (io>=0 && (dup2(io,0)<0 || dup2(io,1)<0)) _exit(126);
		if (secret>=0) {
			if (dup2(secret,3)<0 || fcntl(3,F_SETFD,0)<0 ||
			    setenv("LUXAIR_PIN_FD","3",1)) _exit(126);
			if (secret!=3) close(secret);
		} else if (unsetenv("LUXAIR_PIN_FD")) _exit(126);
		execv(exe,args); _exit(127);
	}
	if (secret>=0) close(secret);
	if (pid<0) return 0;
	setpgid(pid,pid);
	child[which].pid=pid;
	return 1;
}
static int reaped(enum service which)
{
	pid_t pid=child[which].pid;
	if (!pid) return 1;
	pid_t r=waitpid(pid,NULL,WNOHANG);
	if (r==0 || (r<0 && errno!=ECHILD)) return 0;
	/* Independently supervised trees: reap lingering helpers if their direct
	 * supervisor died before cleaning up. Never signal the Cast menu group. */
	kill(-pid,SIGKILL);
	child[which].pid=0;
	child[which].retry=now()+800;
	return 1;
}
static void stop_set(int mask)
{
	for (int i=0;i<SERVICES;i++)
		if ((mask&(1<<i)) && child[i].pid>0) kill(child[i].pid,SIGTERM);
	if ((mask&(1<<VIDEO)) && channel>=0) {close(channel); channel=-1;}
	long long end=now()+650;
	int killing=0;
	for (;;) {
		int live=0;
		for (int i=0;i<SERVICES;i++) if ((mask&(1<<i)) && !reaped(i)) live++;
		if (!live || (quit && mask!=ALL)) break;
		if (!killing && now()>=end) {
			killing=1;
			for (int i=0;i<SERVICES;i++) if ((mask&(1<<i)) && child[i].pid>0)
				kill(-child[i].pid,SIGKILL);
		}
		/* SIGKILL can remain pending in an uninterruptible kernel call. */
		if (mask==ALL && killing && now()>=end+200) break;
		usleep(10000);
	}
	if (mask&(1<<VIDEO)) {classic=WAIT; ticket[0]=sender[0]=0; line_used=0; listening=0;}
	if (mask&(1<<MIRROR)) {mirror_ready=mirror_ack=0; memset(&mirror,0,sizeof(mirror));}
}
static int send_line(const char *verb,const char *value)
{
	char line[100];
	int n=snprintf(line,sizeof(line),"%s %s\n",verb,value);
	return channel>=0 && send(channel,line,n,MSG_NOSIGNAL|MSG_DONTWAIT)==n;
}
static void start_video(void)
{
	struct stat st;
	child[VIDEO].retry=now()+1000;
	if (!wifi(ip,mac) || (mkdir(spool,0700) && errno!=EEXIST) || lstat(spool,&st) ||
	    !S_ISDIR(st.st_mode) || st.st_uid!=geteuid() || (st.st_mode&0077)) return;
	char addr[32];
	snprintf(addr,sizeof(addr),"%s:7000",ip);
	char *args[]={"luxairvideo","-listen",addr,"-deviceid",mac,"-spool",(char *)spool,NULL};
	int pair[2];
	if (socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)) return;
	if (start(VIDEO,args,pair[1])) {
		channel=pair[0];
		if (!send_line("PIN",pin)) stop_set(CLASSIC);
	} else close(pair[0]);
	close(pair[1]);
}
static int on_video_line(char *line)
{
	if (!strcmp(line,"READY") && !listening) {
		char *args[]={"luxairannounce",ip,mac,"7000",NULL};
		listening=start(ANNOUNCE,args,-1);
		return listening;
	}
	if (!strcmp(line,"IDLE")) {
		classic=WAIT; ticket[0]=sender[0]=0;
		return 1;
	}
	if (!strncmp(line,"REQUEST ",8) && listening) {
		char t[65],p[INET_ADDRSTRLEN],extra;
		struct in_addr addr;
		if (sscanf(line+8,"%64s %15s %c",t,p,&extra)!=2 || !inet_pton(AF_INET,p,&addr) ||
		    !strlen(t) || strspn(t,"0123456789abcdefABCDEF")!=strlen(t)) return 0;
		if (classic!=WAIT || (mirror_ready && strcmp(mirror.state,"waiting")))
			return send_line("DENY",t);
		strcpy(ticket,t); strcpy(sender,p); classic=ASK;
		return 1;
	}
	return 0;
}
static void read_video(void)
{
	char data[512];
	ssize_t n=recv(channel,data,sizeof(data),MSG_DONTWAIT);
	if (n<0 && (errno==EAGAIN || errno==EINTR)) return;
	if (n<=0) {stop_set(CLASSIC); return;}
	for (int i=0;i<n;i++) {
		if (data[i]=='\n') {
			linebuf[line_used]=0; line_used=0;
			if (!on_video_line(linebuf)) {stop_set(CLASSIC); return;}
		} else if (line_used<sizeof(linebuf)-1) linebuf[line_used++]=data[i];
		else {stop_set(CLASSIC); return;}
	}
}
/* lxrx acquires this flock only after luxplay opens the downloaded MP4. The
 * kernel supplies its PID; another receiver's lock cannot mark this one playing. */
static int video_has_decoder(void)
{
	struct stat st;
	if (stat("lxrx.lock",&st)) return 0;
	FILE *in=fopen("/proc/locks","r");
	if (!in) return 0;
	char line[256]; int ok=0;
	while (fgets(line,sizeof(line),in)) {
		int pid; unsigned maj,min; unsigned long long ino;
		if (sscanf(line,"%*u: FLOCK ADVISORY WRITE %d %x:%x:%llu",&pid,&maj,&min,&ino)==4 &&
		    maj==major(st.st_dev) && min==minor(st.st_dev) && ino==st.st_ino &&
		    getpgid(pid)==child[VIDEO].pid) {ok=1; break;}
	}
	fclose(in); return ok;
}

static void update_children(void)
{
	if (child[AUDIO].pid && reaped(AUDIO)) memset(&audio,0,sizeof(audio));
	if (child[MIRROR].pid && reaped(MIRROR)) stop_set(1<<MIRROR);
	if ((child[VIDEO].pid && reaped(VIDEO)) || (child[ANNOUNCE].pid && reaped(ANNOUNCE)))
		stop_set(CLASSIC);
	long long t=now();
	if (!child[AUDIO].pid && t>=child[AUDIO].retry) {
		char *args[]={"luxairplay","--headless",NULL};
		child[AUDIO].retry=t+1500;
		start(AUDIO,args,-1);
	}
	if (child[AUDIO].pid && read_state("luxairplay.state",&audio,&child[AUDIO].previous) &&
	    strcmp(audio.pin,pin)) {
		stop_set(1<<AUDIO);
		child[AUDIO].retry=LLONG_MAX;
		memset(&audio,0,sizeof(audio));
	}
	if (!child[VIDEO].pid && t>=child[VIDEO].retry) start_video();
	if (!child[MIRROR].pid && t>=child[MIRROR].retry && classic==WAIT) {
		char *args[]={"luxairmirror",NULL};
		child[MIRROR].retry=t+1500;
		start(MIRROR,args,-1);
	}
	if (child[MIRROR].pid) {
		struct fields next;
		/* Atomic inode replacements may coincide with this poll. Only a
		 * complete snapshot from this generation changes the challenge. */
		if (read_state("luxairmirror.state",&next,&child[MIRROR].previous) &&
		    (!strcmp(next.state,"waiting") || !strcmp(next.state,"asking") ||
		     !strcmp(next.state,"starting") || !strcmp(next.state,"playing"))) {
			if ((!strcmp(next.state,"asking") || !strcmp(next.state,"waiting")) &&
			    strcmp(next.pin,pin)) {
				stop_set(1<<MIRROR);
				child[MIRROR].retry=LLONG_MAX;
				return;
			}
			if (!strcmp(next.state,"waiting")) mirror_ack=0;
			mirror=next;
			mirror_ready=1;
		}
	}
}

static void deny(void)
{
	if (classic==ASK || (classic==START && ticket[0])) {
		if (!send_line("DENY",ticket)) stop_set(CLASSIC);
		else {classic=WAIT; ticket[0]=sender[0]=0;}
	} else if (classic==PLAY || classic==START) stop_set(CLASSIC);
	else if (mirror_ready && strcmp(mirror.state,"waiting")) stop_set(1<<MIRROR);
	else if (child[AUDIO].pid && !strcmp(audio.state,"playing")) {
		stop_set(1<<AUDIO);
		memset(&audio,0,sizeof(audio));
	}
}
static int tick(void)
{
	int challenge=mirror_ready && !strcmp(mirror.state,"asking");
	int mstart=mirror_ready && !strcmp(mirror.state,"starting");
	int mplay=mirror_ready && !strcmp(mirror.state,"playing");
	if ((challenge || mstart || mplay) && classic!=WAIT) {
		if (classic==ASK) deny();
		else {stop_set(1<<MIRROR); challenge=mstart=mplay=0;}
	}
	/* The phone completes pairing using the projected PIN. The first AU
	 * subsequently requests screen release, including for paired phones. */
	enum phase state=classic;
	const char *peer=sender;
	if (challenge || mstart || mplay) {
		state=mplay ? PLAY : mstart ? START : WAIT;
		peer=mirror.peer;
	}
	if (!publish(state,peer,pin)) return 0;
	if (mstart && !mirror_ack && front_released()) {
		if (!kill(child[MIRROR].pid,SIGUSR1)) mirror_ack=1;
	}
	if (classic==START) {
		if (ticket[0]) {
			if (front_released()) {
				if (!send_line("ALLOW",ticket)) stop_set(CLASSIC);
				else ticket[0]=0;
			} else if (now()>=front_deadline) deny();
		} else if (video_has_decoder()) classic=PLAY;
	}
	return 1;
}
static int supervisor(int sigfd)
{
	while (!quit) {
		update_children();
		if (quit || !tick()) break;
		struct pollfd fds[]={{sigfd,POLLIN,0},{channel,POLLIN,0}};
		int r=poll(fds,2,40);
		if (r<0 && errno==EINTR) continue;
		if (r<0) return 1;
		if (quit) break;
		if (fds[0].revents&POLLIN) {
			struct signalfd_siginfo info;
			while (read(sigfd,&info,sizeof(info))==sizeof(info)) {
				if (info.ssi_signo==SIGUSR2) deny();
				else if (info.ssi_signo==SIGUSR1 && classic==ASK) {
					classic=START; front_deadline=now()+7000;
				}
			}
		}
		if (fds[1].fd==channel && channel>=0 && fds[1].revents) read_video();
	}
	return quit ? 0 : 1;
}
int main(int argc,char **argv)
{
	if (argc!=2 || strcmp(argv[1],"--headless")) return 2;
	library=setting("LUXAIRGROUP_LIB","/usr/local/lib/luxairplay");
	iface=setting("LUXAIRGROUP_IFACE","wlan0");
	spool=setting("LUXAIRGROUP_SPOOL","/var/lib/luxmips/airvideo");
	const char *run=setting("LUXAIRGROUP_RUN","/run");
	if (*library!='/' || *spool!='/' || *run!='/') return 2;
	umask(077);
	if (chdir(run)) return 1;
	int lock=open("luxairgroup.lock",O_NOFOLLOW|O_RDWR|O_CREAT|O_CLOEXEC,0600);
	if (lock<0 || flock(lock,LOCK_EX|LOCK_NB)) return 1;
	struct sigaction sa={.sa_handler=halt};
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM,&sa,NULL); sigaction(SIGINT,&sa,NULL); sigaction(SIGHUP,&sa,NULL);
	signal(SIGPIPE,SIG_IGN);
	sigset_t mask;
	sigemptyset(&mask); sigaddset(&mask,SIGUSR1); sigaddset(&mask,SIGUSR2);
	if (sigprocmask(SIG_BLOCK,&mask,NULL)) return 1;
	int sigfd=signalfd(-1,&mask,SFD_CLOEXEC|SFD_NONBLOCK);
	if (sigfd<0 || !new_pin(lock)) return 1;
	int rc=supervisor(sigfd);
	unlink("luxairgroup.state");
	stop_set(ALL);
	close(sigfd); close(lock);
	return rc;
}
