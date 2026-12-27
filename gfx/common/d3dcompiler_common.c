/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2014-2018 - Ali Bouhlel
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#define CINTERFACE

#include <string.h>

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "d3dcompiler_common.h"
#include "dxgi_common.h"
#include "../../verbosity.h"

#if defined(HAVE_DYLIB) && !defined(__WINRT__)
#include <dynamic/dylib.h>

/* TODO/FIXME - static globals */
static dylib_t     d3dcompiler_dll;
static const char* d3dcompiler_dll_list[] = {
   "D3DCompiler_47.dll", "D3DCompiler_46.dll", "D3DCompiler_45.dll", "D3DCompiler_44.dll",
   "D3DCompiler_43.dll", "D3DCompiler_42.dll", "D3DCompiler_41.dll", "D3DCompiler_40.dll",
   "D3DCompiler_39.dll", "D3DCompiler_38.dll", "D3DCompiler_37.dll", "D3DCompiler_36.dll",
   "D3DCompiler_35.dll", "D3DCompiler_34.dll", "D3DCompiler_33.dll", NULL,
};

HRESULT WINAPI D3DCompile(
      LPCVOID pSrcData,
      SIZE_T  SrcDataSize,
      LPCSTR  pSourceName,
      CONST D3D_SHADER_MACRO* pDefines,
      ID3DInclude*            pInclude,
      LPCSTR                  pEntrypoint,
      LPCSTR                  pTarget,
      UINT                    Flags1,
      UINT                    Flags2,
      ID3DBlob**              ppCode,
      ID3DBlob**              ppErrorMsgs)
{
   static pD3DCompile fp;
   const char** dll_name = d3dcompiler_dll_list;
   while (!d3dcompiler_dll && *dll_name)
      d3dcompiler_dll = dylib_load(*dll_name++);

   if (!d3dcompiler_dll)
      return TYPE_E_CANTLOADLIBRARY;

   if (!fp)
      if (!(fp = (pD3DCompile)dylib_proc(d3dcompiler_dll, "D3DCompile")))
         return TYPE_E_DLLFUNCTIONNOTFOUND;
   return fp(
         pSrcData, SrcDataSize, pSourceName,
         pDefines, pInclude, pEntrypoint, pTarget,
         Flags1,   Flags2, ppCode, ppErrorMsgs);
}

HRESULT WINAPI D3DCompileFromFile(
      LPCWSTR                 pFileName,
      const D3D_SHADER_MACRO* pDefines,
      ID3DInclude*            pInclude,
      LPCSTR                  pEntrypoint,
      LPCSTR                  pTarget,
      UINT                    Flags1,
      UINT                    Flags2,
      ID3DBlob**              ppCode,
      ID3DBlob**              ppErrorMsgs)
{
   typedef HRESULT(WINAPI * pD3DCompileFromFile)(
         LPCWSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**,
         ID3DBlob**);
   static pD3DCompileFromFile fp;
   const char** dll_name = d3dcompiler_dll_list;
   while (!d3dcompiler_dll && *dll_name)
      d3dcompiler_dll = dylib_load(*dll_name++);

   if (!d3dcompiler_dll)
	   return TYPE_E_CANTLOADLIBRARY;

   if (!fp)
      if (!(fp = (pD3DCompileFromFile)dylib_proc(d3dcompiler_dll,
"D3DCompileFromFile")))
         return TYPE_E_DLLFUNCTIONNOTFOUND;
   return fp(
         pFileName, pDefines, pInclude, pEntrypoint, pTarget, Flags1, Flags2, ppCode, ppErrorMsgs);
}

HRESULT WINAPI
        D3DReflect(LPCVOID pSrcData, SIZE_T SrcDataSize, REFIID pInterface, void** ppReflector)
{
   typedef HRESULT(WINAPI * pD3DCompileFromFile)(LPCVOID, SIZE_T, REFIID, void**);
   static pD3DCompileFromFile fp;

   const char** dll_name = d3dcompiler_dll_list;
   while (!d3dcompiler_dll && *dll_name)
      d3dcompiler_dll = dylib_load(*dll_name++);

   if (!d3dcompiler_dll)
      return TYPE_E_CANTLOADLIBRARY;

   if (!fp)
      if (!(fp = (pD3DCompileFromFile)dylib_proc(d3dcompiler_dll,
"D3DReflect")))
         return TYPE_E_DLLFUNCTIONNOTFOUND;
   return fp(pSrcData, SrcDataSize, pInterface, ppReflector);
}
#endif

#ifdef HAVE_D3D_SHADER_CACHE
#include <stdlib.h>
#include <compat/strl.h>
#include <encodings/crc32.h>
#include <features/features_cpu.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include "../../paths.h"

/* shader_cache.bin: the magic, then for each shader a head and its bytecode */
#define D3D_CACHE_MAGIC   "RRSHADE1"
#define D3D_CACHE_ENTRIES 512
#define D3D_CACHE_BYTES   (4 * 1024 * 1024)

typedef struct
{
   uint64_t key[2];   /* of source, entry point and target */
   uint32_t size;
   uint32_t crc;
} d3d_cache_head_t;

/* The thread that has the driver only: no two compile at once */
static struct
{
   d3d_cache_head_t head[D3D_CACHE_ENTRIES];
   void *code[D3D_CACHE_ENTRIES];
   unsigned num;
   size_t bytes;
   bool read, dirty;
   unsigned hits, misses;    /* since the last flush */
   retro_time_t usec;
} d3d_cache;

static uint64_t d3d_cache_hash(uint64_t h, const char *s, size_t len)
{
   size_t i;
   for (i = 0; i < len; i++)
      h = (h ^ (uint8_t)s[i]) * 0x100000001b3ULL;
   return (h ^ 0xff) * 0x100000001b3ULL; /* "a" "bc" is not "ab" "c" */
}

static void d3d_cache_key(uint64_t *key, const char *src, size_t len, LPCSTR entrypoint, LPCSTR target)
{
   int i;
   for (i = 0; i < 2; i++)
   {
      key[i] = i ? 0x9ae16a3b2f90404fULL : 0xcbf29ce484222325ULL;
      key[i] = d3d_cache_hash(key[i], src, len);
      key[i] = d3d_cache_hash(key[i], entrypoint, strlen(entrypoint));
      key[i] = d3d_cache_hash(key[i], target, strlen(target));
   }
}

static bool d3d_cache_path(char *s, size_t len)
{
   char dir[PATH_MAX_LENGTH];
   const char *cfg = path_get(RARCH_PATH_CONFIG);
   if (!cfg || !*cfg)
      return false;
   strlcpy(dir, cfg, sizeof(dir));
   path_basedir(dir);
   fill_pathname_join_special(s, dir, "shader_cache.bin", len);
   return true;
}

static bool d3d_cache_add(const uint64_t *key, const void *code, size_t size)
{
   void *copy;
   d3d_cache_head_t *h = &d3d_cache.head[d3d_cache.num];
   if (     !size || d3d_cache.num >= D3D_CACHE_ENTRIES
         || d3d_cache.bytes + size > D3D_CACHE_BYTES
         || !(copy = malloc(size)))
      return false;
   memcpy(copy, code, size);
   h->key[0]                       = key[0];
   h->key[1]                       = key[1];
   h->size                         = (uint32_t)size;
   h->crc                          = encoding_crc32(0, (const uint8_t*)copy, size);
   d3d_cache.code[d3d_cache.num++] = copy;
   d3d_cache.bytes                += size;
   return true;
}

/* A file that ends too early or was damaged is good up to there */
static void d3d_cache_read(void)
{
   char path[PATH_MAX_LENGTH];
   void *buf   = NULL;
   int64_t len = 0, at = sizeof(D3D_CACHE_MAGIC) - 1;
   if (d3d_cache.read)
      return;
   if (!d3d_cache_path(path, sizeof(path)))
      return;
   d3d_cache.read = true;
   if (!path_is_valid(path) || !filestream_read_file(path, &buf, &len) || !buf)
      return;
   if (len >= at && !memcmp(buf, D3D_CACHE_MAGIC, (size_t)at))
      while (at + (int64_t)sizeof(d3d_cache_head_t) <= len)
      {
         d3d_cache_head_t h;
         const uint8_t *code = (const uint8_t*)buf + at + sizeof(h);
         memcpy(&h, (const uint8_t*)buf + at, sizeof(h));
         if (     !h.size || at + (int64_t)sizeof(h) + h.size > len
               || encoding_crc32(0, code, h.size) != h.crc
               || !d3d_cache_add(h.key, code, h.size))
            break;
         at += (int64_t)sizeof(h) + h.size;
      }
   free(buf);
}

static bool d3d_cache_get(const uint64_t *key, D3DBlob *out)
{
   unsigned i;
   for (i = 0; i < d3d_cache.num; i++)
   {
      D3DBlob blob = NULL;
      if (d3d_cache.head[i].key[0] != key[0] || d3d_cache.head[i].key[1] != key[1])
         continue;
      if (FAILED(D3DCreateBlob(d3d_cache.head[i].size, &blob)) || !blob)
         return false;
      memcpy(blob->lpVtbl->GetBufferPointer(blob), d3d_cache.code[i], d3d_cache.head[i].size);
      *out = blob;
      return true;
   }
   return false;
}

void d3d_shader_cache_flush(void)
{
   if (d3d_cache.hits || d3d_cache.misses)
      RARCH_LOG("[D3D] Shaders: %u compiled, %u kept ones, %d ms.\n",
            d3d_cache.misses, d3d_cache.hits, (int)(d3d_cache.usec / 1000));
   d3d_cache.hits = d3d_cache.misses = 0;
   d3d_cache.usec = 0;
   if (d3d_cache.dirty)
   {
      char path[PATH_MAX_LENGTH];
      size_t at     = sizeof(D3D_CACHE_MAGIC) - 1;
      size_t size   = at + d3d_cache.num * sizeof(d3d_cache_head_t) + d3d_cache.bytes;
      uint8_t *buf  = (uint8_t*)malloc(size);
      unsigned i;
      d3d_cache.dirty = false; /* once is enough: without the file it is as before */
      if (!buf)
         return;
      memcpy(buf, D3D_CACHE_MAGIC, at);
      for (i = 0; i < d3d_cache.num; i++)
      {
         memcpy(buf + at, &d3d_cache.head[i], sizeof(d3d_cache_head_t));
         at += sizeof(d3d_cache_head_t);
         memcpy(buf + at, d3d_cache.code[i], d3d_cache.head[i].size);
         at += d3d_cache.head[i].size;
      }
      if (d3d_cache_path(path, sizeof(path)))
         filestream_write_file_atomic(path, buf, (int64_t)size);
      free(buf);
   }
}
#endif

static bool d3d_compile_now(const char* src, size_t len,
      LPCSTR src_name, LPCSTR entrypoint, LPCSTR target, D3DBlob* out)
{
   D3DBlob err = NULL;
#ifdef DEBUG
   UINT compileflags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
   UINT compileflags = 0;
#endif

   if (FAILED(D3DCompile(
             src, len, src_name, NULL, NULL,
             entrypoint, target, compileflags, 0, out, &err)))
   {
      if (err)
      {
         const char* msg = (const char*)err->lpVtbl->GetBufferPointer(err);
         if (msg)
         {
            RARCH_ERR("D3DCompile failed: %s.\n", msg);
            /* Place a breakpoint here, if you want,
               to see shader compilation issues */
         }
         Release(err);
      }
      return false;
   }

   return true;
}

bool d3d_compile(const char* src, size_t len,
      LPCSTR src_name, LPCSTR entrypoint, LPCSTR target, D3DBlob* out)
{
   if (!len)
      len = strlen(src);
#ifdef HAVE_D3D_SHADER_CACHE
   {
      uint64_t key[2];
      bool ok;
      retro_time_t start = cpu_features_get_time_usec();
      d3d_cache_read();
      d3d_cache_key(key, src, len, entrypoint, target);
      if ((ok = d3d_cache_get(key, out)))
         d3d_cache.hits++;
      else if ((ok = d3d_compile_now(src, len, src_name, entrypoint, target, out)))
      {
         d3d_cache.misses++;
         if (d3d_cache_add(key, (*out)->lpVtbl->GetBufferPointer(*out),
                  (*out)->lpVtbl->GetBufferSize(*out)))
            d3d_cache.dirty = true;
      }
      d3d_cache.usec += cpu_features_get_time_usec() - start;
      return ok;
   }
#else
   return d3d_compile_now(src, len, src_name, entrypoint, target, out);
#endif
}

bool d3d_compile_from_file(LPCWSTR filename,
      LPCSTR entrypoint, LPCSTR target, D3DBlob* out)
{
   D3DBlob err = NULL;
#ifdef DEBUG
   UINT compileflags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
   UINT compileflags = 0;
#endif

   if (FAILED(D3DCompileFromFile(
             filename, NULL, NULL, entrypoint,
             target, compileflags, 0, out, &err)))
   {
      if (err)
      {
         const char* msg = (const char*)err->lpVtbl->GetBufferPointer(err);
         if (msg)
            RARCH_ERR("D3DCompile failed: %s.\n", msg);
         Release(err);
      }
      return false;
   }

   return true;
}
