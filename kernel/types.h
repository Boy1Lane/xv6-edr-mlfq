typedef unsigned int   uint;
typedef unsigned short ushort;
typedef unsigned char  uchar;

typedef unsigned char uint8;
typedef unsigned short uint16;
typedef unsigned int  uint32;
#ifdef _WIN32
typedef unsigned long long uint64;
#else
typedef unsigned long uint64;
#endif

typedef uint64 pde_t;

struct alert_entry {
  int pid;
  int parent_pid;
  uint8 reason;
  uint8 severity; // 1 = WARN, 2 = QUARANTINED
  char reason_str[32];
  uint64 tick;
  char name[16];
};
