#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"

struct spinlock tickslock;
uint ticks;

extern char trampoline[], uservec[];
extern uint edr_last_window;
extern struct spinlock edr_global_lock;

// in kernelvec.S, calls kerneltrap().
void kernelvec();

extern int devintr();

void
trapinit(void)
{
  initlock(&tickslock, "time");
}

// set up to take exceptions and traps while in the kernel.
void
trapinithart(void)
{
  w_stvec((uint64)kernelvec);
}

// mlfq_tick -- handle MLFQ/RR accounting on a timer interrupt.
// Called from usertrap() and kerneltrap(). Returns 1 if caller should yield.
int
mlfq_tick(void)
{
  struct proc *p = myproc();
  int need_yield = 0;

  if(p){
    uint64 now = r_time();
#if SCHED_MODE != 1
    int cur_prio = 0;
    int demoted = 0;
#endif

    acquire(&p->lock);
    if(p->dispatch_time != 0 && now > p->dispatch_time)
      p->run_cycles += (now - p->dispatch_time);
    p->dispatch_time = now;
    p->ticks_used++;
    p->total_runtime++;

#if SCHED_MODE == 1
    if(p->ticks_used >= QUANTUM_RR){
      p->ticks_used = 0;
      p->run_cycles = 0;
      need_yield = 1;
    }
#else
    int quantum = (p->priority == 0) ? QUANTUM_0 :
                  (p->priority == 1) ? QUANTUM_1 : QUANTUM_2;
    if(p->ticks_used >= quantum || p->run_cycles >= (uint64)quantum * TICK_CYCLES){
      if(p->priority < MLFQ_LEVELS - 1)
        p->priority++;
      p->ticks_used = 0;
      p->run_cycles = 0;
      demoted = 1;
      need_yield = 1;
    }
    cur_prio = p->priority;
#endif
    release(&p->lock);

#if SCHED_MODE != 1
    if(!demoted && has_higher_priority(cur_prio)){
      need_yield = 1;
    }
#endif
  }

  return need_yield;
}

//
// handle an interrupt, exception, or system call from user space.
// called from, and returns to, trampoline.S
// return value is user satp for trampoline.S to switch to.
//
uint64
usertrap(void)
{
  int which_dev = 0;

  if((r_sstatus() & SSTATUS_SPP) != 0)
    panic("usertrap: not from user mode");

  // send interrupts and exceptions to kerneltrap(),
  // since we're now in the kernel.
  w_stvec((uint64)kernelvec);  //DOC: kernelvec

  struct proc *p = myproc();
  
  // save user program counter.
  p->trapframe->epc = r_sepc();
  
  if(r_scause() == 8){
    // system call

    if(killed(p))
      kexit(-1);

    // sepc points to the ecall instruction,
    // but we want to return to the next instruction.
    p->trapframe->epc += 4;

    // an interrupt will change sepc, scause, and sstatus,
    // so enable only now that we're done with those registers.
    intr_on();

    syscall();
  } else if((which_dev = devintr()) != 0){
    // ok
  } else if((r_scause() == 15 || r_scause() == 13) &&
            vmfault(p->pagetable, r_stval(), (r_scause() == 13)? 1 : 0) != 0) {
    // page fault on lazily-allocated page
  } else {
    printf("usertrap(): unexpected scause 0x%lx pid=%d\n", r_scause(), p->pid);
    printf("            sepc=0x%lx stval=0x%lx\n", r_sepc(), r_stval());
    setkilled(p);
  }

  if(killed(p))
    kexit(-1);

  // give up the CPU if this is a timer interrupt.
  if(which_dev == 2){
    if(mlfq_tick())
      yield();
    if(killed(p))
      kexit(-1);
  }

  prepare_return();

  // the user page table to switch to, for trampoline.S
  uint64 satp = MAKE_SATP(p->pagetable);

  // return to trampoline.S; satp value in a0.
  return satp;
}

//
// set up trapframe and control registers for a return to user space
//
void
prepare_return(void)
{
  struct proc *p = myproc();

  // we're about to switch the destination of traps from
  // kerneltrap() to usertrap(). because a trap from kernel
  // code to usertrap would be a disaster, turn off interrupts.
  intr_off();

  // send syscalls, interrupts, and exceptions to uservec in trampoline.S
  uint64 trampoline_uservec = TRAMPOLINE + (uservec - trampoline);
  w_stvec(trampoline_uservec);

  // set up trapframe values that uservec will need when
  // the process next traps into the kernel.
  p->trapframe->kernel_satp = r_satp();         // kernel page table
  p->trapframe->kernel_sp = p->kstack + PGSIZE; // process's kernel stack
  p->trapframe->kernel_trap = (uint64)usertrap;
  p->trapframe->kernel_hartid = r_tp();         // hartid for cpuid()

  // set up the registers that trampoline.S's sret will use
  // to get to user space.
  
  // set S Previous Privilege mode to User.
  unsigned long x = r_sstatus();
  x &= ~SSTATUS_SPP; // clear SPP to 0 for user mode
  x |= SSTATUS_SPIE; // enable interrupts in user mode
  w_sstatus(x);

  // set S Exception Program Counter to the saved user pc.
  w_sepc(p->trapframe->epc);
}

// interrupts and exceptions from kernel code go here via kernelvec,
// on whatever the current kernel stack is.
void 
kerneltrap()
{
  int which_dev = 0;
  uint64 sepc = r_sepc();
  uint64 sstatus = r_sstatus();
  uint64 scause = r_scause();
  
  if((sstatus & SSTATUS_SPP) == 0)
    panic("kerneltrap: not from supervisor mode");
  if(intr_get() != 0)
    panic("kerneltrap: interrupts enabled");

  if((which_dev = devintr()) == 0){
    // interrupt or trap from an unknown source
    printf("scause=0x%lx sepc=0x%lx stval=0x%lx\n", scause, r_sepc(), r_stval());
    panic("kerneltrap");
  }

  // give up the CPU if this is a timer interrupt.
  if(which_dev == 2 && myproc() != 0){
    if(mlfq_tick())
      yield();
  }

  // the yield() may have caused some traps to occur,
  // so restore trap registers for use by kernelvec.S's sepc instruction.
  w_sepc(sepc);
  w_sstatus(sstatus);
}

void
clockintr()
{
  if(cpuid() == 0){
    acquire(&tickslock);
    ticks++;
    uint cur_ticks = ticks;
    wakeup(&ticks);
    release(&tickslock);

#if SCHED_MODE != 1
    // Global anti-starvation priority boost every AGING_INTERVAL ticks.
    if(cur_ticks > 0 && (cur_ticks % AGING_INTERVAL) == 0){
      promote_all();
    }
#endif

    // Adaptive fork-rate baseline EMA window rollover.
    uint cur_win = cur_ticks / EDR_FORK_RATE_WINDOW_TICKS;
    uint last_win = __atomic_load_n(&edr_last_window, __ATOMIC_RELAXED);
    if(cur_win != last_win){
      if(__sync_bool_compare_and_swap(&edr_last_window, last_win, cur_win)){
        edr_ema_update();
      }
    }

    // Last-resort quarantine watchdog sweep.
    if(cur_ticks > 0 && (cur_ticks & 15) == 0)
      edr_quarantine_timeout_sweep();
  }

  // Request the next timer interrupt (also clears pending timer IRQ).
  w_stimecmp(r_time() + TICK_CYCLES);
}

// check if it's an external interrupt or software interrupt,
// and handle it.
// returns 2 if timer interrupt,
// 1 if other device,
// 0 if not recognized.
int
devintr()
{
  uint64 scause = r_scause();

  if(scause == 0x8000000000000009L){
    // this is a supervisor external interrupt, via PLIC.

    // irq indicates which device interrupted.
    int irq = plic_claim();

    if(irq == UART0_IRQ){
      uartintr();
    } else if(irq == VIRTIO0_IRQ){
      virtio_disk_intr();
    } else if(irq){
      printf("unexpected interrupt irq=%d\n", irq);
    }

    // the PLIC allows each device to raise at most one
    // interrupt at a time; tell the PLIC the device is
    // now allowed to interrupt again.
    if(irq)
      plic_complete(irq);

    return 1;
  } else if(scause == 0x8000000000000005L){
    // timer interrupt.
    clockintr();
    return 2;
  } else {
    return 0;
  }
}

