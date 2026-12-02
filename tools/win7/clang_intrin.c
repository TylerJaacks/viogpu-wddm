/*
 * MSVC compiles these as intrinsics; clang-cl emits calls (build-clang.sh only).
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */
unsigned char  __inbyte(unsigned short p)  { unsigned char v;  __asm__ volatile("inb %w1, %b0" : "=a"(v) : "Nd"(p)); return v; }
unsigned short __inword(unsigned short p)  { unsigned short v; __asm__ volatile("inw %w1, %w0" : "=a"(v) : "Nd"(p)); return v; }
unsigned long  __indword(unsigned short p) { unsigned long v;  __asm__ volatile("inl %w1, %k0" : "=a"(v) : "Nd"(p)); return v; }
void __outbyte(unsigned short p, unsigned char v)   { __asm__ volatile("outb %b0, %w1" : : "a"(v), "Nd"(p)); }
void __outword(unsigned short p, unsigned short v)  { __asm__ volatile("outw %w0, %w1" : : "a"(v), "Nd"(p)); }
void __outdword(unsigned short p, unsigned long v)  { __asm__ volatile("outl %k0, %w1" : : "a"(v), "Nd"(p)); }
unsigned long long __readcr8(void) { unsigned long long v; __asm__ volatile("mov %%cr8, %0" : "=r"(v)); return v; }
void __writecr8(unsigned long long v) { __asm__ volatile("mov %0, %%cr8" : : "r"(v) : "memory"); }
void __outbytestring(unsigned short p, unsigned char *b, unsigned long n) { __asm__ volatile("rep outsb" : "+S"(b), "+c"(n) : "d"(p) : "memory"); }
