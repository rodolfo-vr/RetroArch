#include <signal.h>
/* In-process sampling profiler for own libretro cores on the Xbox (24.12.2026). Linked into the core. Does nothing until the file
 * prof-go.txt (content: seconds) appears in the package's LocalState; then samples every thread of the process about once per ms and writes
 * prof-out.txt: CPU time per thread, then for each busy thread module+offset (rounded to 16 bytes) or "jit" with the hit count.
 * Only threads whose cycle counter moved since the last sample are counted, so waiting threads do not show up. */
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXT 128
#define SLOTS 65536
typedef struct { DWORD id; HANDLE h; ULONG64 first, last; unsigned hits; } Th;
typedef struct { ULONG64 rip; unsigned short t; unsigned n; } Slot;
typedef BOOL (WINAPI *QTCT)(HANDLE, PULONG64);
typedef HANDLE (WINAPI *SNAP)(DWORD, DWORD);
typedef BOOL (WINAPI *TNEXT)(HANDLE, LPTHREADENTRY32);
typedef LONG (WINAPI *RES)(ULONG, BOOLEAN, PULONG);

static HMODULE self; static ULONG64 self0, self1;

/* who called the driver or the kernel: address of the innermost frame inside the core, 0 if there is none */
static ULONG64 caller(CONTEXT *c)
{
   int d;
   for (d = 0; d < 48 && c->Rip; d++) {
      ULONG64 base = 0, est; PVOID hd; PRUNTIME_FUNCTION f;
      if (c->Rip >= self0 && c->Rip < self1) return c->Rip;
      f = RtlLookupFunctionEntry(c->Rip, &base, NULL);
      if (!f) { if (d) return 0; c->Rip = *(ULONG64 *)c->Rsp; c->Rsp += 8; continue; }
      RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c->Rip, f, c, &hd, &est, NULL);
   }
   return 0;
}

static void path(char *o, const char *f)
{
   char *l = getenv("LOCALAPPDATA");
   snprintf(o, 600, "%s\\..\\LocalState\\%s", l ? l : ".", f);
}

static const char *out_path;
static void run(int secs)
{
   static Th th[MAXT]; static Slot s[SLOTS], v[SLOTS]; int nt = 0; char p[600]; FILE *f; unsigned total = 0, lost = 0;
   QTCT qt = (QTCT)(void*)GetProcAddress(GetModuleHandleA("kernel32.dll"), "QueryThreadCycleTime");
   DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId(); LARGE_INTEGER q0, q1, qf; int i;
   HMODULE k32 = GetModuleHandleA("kernel32.dll");
   SNAP mk = (SNAP)(void*)GetProcAddress(k32, "CreateToolhelp32Snapshot"); TNEXT t1 = (TNEXT)(void*)GetProcAddress(k32, "Thread32First"), t2 = (TNEXT)(void*)GetProcAddress(k32, "Thread32Next");
   RES res = (RES)(void*)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtSetTimerResolution"); ULONG cur;
   HANDLE snap = mk && t1 && t2 ? mk(TH32CS_SNAPTHREAD, 0) : INVALID_HANDLE_VALUE; THREADENTRY32 te; te.dwSize = sizeof(te);
   memset(s, 0, sizeof(s)); memset(v, 0, sizeof(v)); memset(th, 0, sizeof(th));
   if (out_path) snprintf(p, sizeof(p), "%s", out_path); else path(p, "prof-out.txt");
   if (snap == INVALID_HANDLE_VALUE || !qt) { f = fopen(p, "w"); if (f) { fprintf(f, "no snapshot %lu\n", GetLastError()); fclose(f); } return; }
   if (t1(snap, &te)) do {
      if (te.th32OwnerProcessID == pid && te.th32ThreadID != me && nt < MAXT) {
         HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
         if (h) { th[nt].id = te.th32ThreadID; th[nt].h = h; qt(h, &th[nt].first); th[nt].last = th[nt].first; nt++; }
      }
   } while (t2(snap, &te));
   CloseHandle(snap);
   if (res) res(10000, TRUE, &cur); QueryPerformanceFrequency(&qf); QueryPerformanceCounter(&q0);
   for (;;) {
      QueryPerformanceCounter(&q1);
      if ((q1.QuadPart - q0.QuadPart) / qf.QuadPart >= secs) break;
      for (i = 0; i < nt; i++) {
         ULONG64 c = 0; __attribute__((aligned(16))) CONTEXT ctx;
         if (!qt(th[i].h, &c) || c == th[i].last) continue;
         th[i].last = c;
         ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
         if (SuspendThread(th[i].h) == (DWORD)-1) continue;
         if (GetThreadContext(th[i].h, &ctx)) {
            ULONG64 r = ctx.Rip & ~15ull; unsigned k = (unsigned)((r >> 4) * 2654435761u + i * 40503u) % SLOTS, n;
            for (n = 0; n < 64; n++, k = (k + 1) % SLOTS) {
               if (!s[k].n) { s[k].rip = r; s[k].t = (unsigned short)i; }
               if (s[k].rip == r && s[k].t == i) { s[k].n++; break; }
            }
            if (n == 64) lost++;
            if (!(ctx.Rip >= self0 && ctx.Rip < self1)) {
               r = caller(&ctx) & ~15ull; k = (unsigned)((r >> 4) * 2654435761u + i * 40503u) % SLOTS;
               for (n = 0; r && n < 64; n++, k = (k + 1) % SLOTS) {
                  if (!v[k].n) { v[k].rip = r; v[k].t = (unsigned short)i; }
                  if (v[k].rip == r && v[k].t == i) { v[k].n++; break; }
               }
            }
            th[i].hits++; total++;
         }
         ResumeThread(th[i].h);
      }
      Sleep(1);
   }
   QueryPerformanceCounter(&q1); if (res) res(10000, FALSE, &cur);
   f = fopen(p, "w"); if (!f) return;
   { ULONG64 a, b; LARGE_INTEGER z; ULONG64 t0 = __builtin_ia32_rdtsc(); a = t0; Sleep(200); b = __builtin_ia32_rdtsc(); QueryPerformanceCounter(&z);
     fprintf(f, "seconds %.2f samples %u lost %u tsc_mhz %.0f\n", (double)(q1.QuadPart - q0.QuadPart) / qf.QuadPart, total, lost, (b - a) / 200e3); }
   for (i = 0; i < nt; i++) { ULONG64 c = 0; qt(th[i].h, &c); if (c - th[i].first > 50000000ull) fprintf(f, "thread %d id %lu mcycles %llu hits %u\n", i, th[i].id, (unsigned long long)((c - th[i].first) / 1000000), th[i].hits); }
   for (i = 0; i < SLOTS; i++) if (s[i].n) {
      HMODULE m = NULL; char nm[300] = "jit", *b = nm;
      if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(ULONG_PTR)s[i].rip, &m) && m) {
         GetModuleFileNameA(m, nm, sizeof(nm)); b = strrchr(nm, '\\'); b = b ? b + 1 : nm;
      }
      fprintf(f, "%u %d %s %llx\n", s[i].n, s[i].t, m == self ? "SELF" : b, (unsigned long long)(s[i].rip - (ULONG64)(ULONG_PTR)m));
   }
   for (i = 0; i < SLOTS; i++) if (v[i].n) fprintf(f, "%u %d VIA %llx\n", v[i].n, v[i].t, (unsigned long long)(v[i].rip - self0));
   fclose(f);
   /* machine code around the hot spots of compiled game code, for the disassembler: "hits thread address start hex" */
   strcat(p, ".code"); f = fopen(p, "w");
   if (f) {
      for (i = 0; i < SLOTS; i++) if (s[i].n >= 10) {
         HMODULE m = NULL; unsigned char b[224]; SIZE_T got = 0; unsigned j; ULONG64 a = s[i].rip - 96;
         if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(ULONG_PTR)s[i].rip, &m) && m) continue;
         if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(ULONG_PTR)a, b, sizeof(b), &got)) continue;
         fprintf(f, "%u %d %llx %llx ", s[i].n, s[i].t, (unsigned long long)s[i].rip, (unsigned long long)a);
         for (j = 0; j < got; j++) fprintf(f, "%02x", b[j]);
         fputc('\n', f);
      }
      fclose(f);
   }
   for (i = 0; i < nt; i++) CloseHandle(th[i].h);
}

static volatile LONG stop_; static HANDLE thr;
static DWORD WINAPI loop(LPVOID x)
{
   char p[600]; (void)x; path(p, "prof-go.txt");
   while (!stop_) {
      FILE *f = fopen(p, "r");
      if (f) { int n = 20; if (fscanf(f, "%d", &n) != 1) n = 20; fclose(f); remove(p); run(n < 1 ? 20 : n > 120 ? 120 : n); }
      Sleep(500);
   }
   return 0;
}

/* Notes why the app ends: address, thread and all return addresses inside the core that lie on the stack -> crash-out.txt */
static LONG notes;
static void crash_note(const char *why, ULONG64 code, ULONG64 at, ULONG64 info, const ULONG64 *sp)
{
   char p[600]; FILE *f; HMODULE m = NULL; char nm[300] = "?"; int i, k = 0; MEMORY_BASIC_INFORMATION mi; const ULONG64 *end;
   if (InterlockedIncrement(&notes) > 12) return;
   path(p, "crash-out.txt"); f = fopen(p, "a"); if (!f) return;
   if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(ULONG_PTR)at, &m) && m) GetModuleFileNameA(m, nm, sizeof(nm));
   { SYSTEMTIME t; GetSystemTime(&t); fprintf(f, "%02d:%02d:%02d %s code %llx at %s+%llx info %llx thread %lu\n stack", t.wHour, t.wMinute, t.wSecond, why, (unsigned long long)code, strrchr(nm, '\\') ? strrchr(nm, '\\') + 1 : nm, (unsigned long long)(at - (ULONG64)(ULONG_PTR)m), (unsigned long long)info, GetCurrentThreadId()); }
   if (VirtualQuery(sp, &mi, sizeof(mi))) for (end = (const ULONG64 *)((char *)mi.BaseAddress + mi.RegionSize), i = 0; sp + i < end && i < 3000 && k < 40; i++)
      if (sp[i] >= self0 + 4096 && sp[i] < self1) { fprintf(f, " %llx", (unsigned long long)(sp[i] - self0)); k++; }
   fputc('\n', f); fclose(f);
}
static LONG CALLBACK veh(EXCEPTION_POINTERS *x)
{
   DWORD c = x->ExceptionRecord->ExceptionCode;
   if (c == 0xC0000005 || c == 0xC000001D || c == 0xC0000094 || c == 0xC0000096 || c == 0xC0000374 || c == 0xC0000409 || c == 0x20474343 || c == 0xE06D7363)
      crash_note("exception", c, x->ContextRecord->Rip, x->ExceptionRecord->NumberParameters > 1 ? x->ExceptionRecord->ExceptionInformation[1] : 0, (const ULONG64 *)(ULONG_PTR)x->ContextRecord->Rsp);
   return EXCEPTION_CONTINUE_SEARCH;
}
static void on_abort(int sig) { ULONG64 here = 0; crash_note("abort", sig, (ULONG64)(ULONG_PTR)__builtin_return_address(0), 0, &here); }
static void on_exit_(void) { ULONG64 here = 0; if (thr) crash_note("exit", 0, (ULONG64)(ULONG_PTR)__builtin_return_address(0), 0, &here); }
static void *veh_handle;

/* call from retro_load_game and retro_unload_game: a thread must not outlive the core DLL */
void sampler_start(void)
{
   if (thr) return;
   GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(ULONG_PTR)&sampler_start, &self);
   self0 = (ULONG64)(ULONG_PTR)self; self1 = self0 + ((IMAGE_NT_HEADERS *)((char *)self + ((IMAGE_DOS_HEADER *)self)->e_lfanew))->OptionalHeader.SizeOfImage;
   notes = 0; veh_handle = AddVectoredExceptionHandler(1, veh); signal(SIGABRT, on_abort); { static int once; if (!once++) atexit(on_exit_); }
   stop_ = 0; thr = CreateThread(NULL, 0, loop, NULL, 0, NULL); if (thr) SetThreadPriority(thr, THREAD_PRIORITY_HIGHEST);
}
void sampler_stop(void) { if (veh_handle) { RemoveVectoredExceptionHandler(veh_handle); veh_handle = NULL; signal(SIGABRT, SIG_DFL); } if (thr) { stop_ = 1; WaitForSingleObject(thr, 130000); CloseHandle(thr); thr = NULL; } }

/* as a DLL for programs that are not libretro cores: profiles the host program itself (SELF = the exe), blocks for secs seconds */
__declspec(dllexport) void sampler_profile(int secs, const char *output)
{
   self = GetModuleHandleA(NULL);
   self0 = (ULONG64)(ULONG_PTR)self; self1 = self0 + ((IMAGE_NT_HEADERS *)((char *)self + ((IMAGE_DOS_HEADER *)self)->e_lfanew))->OptionalHeader.SizeOfImage;
   out_path = output; run(secs < 1 ? 20 : secs > 120 ? 120 : secs); out_path = NULL;
}
