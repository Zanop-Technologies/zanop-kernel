#ifndef KTOOLS_KJAVA_HPP
#define KTOOLS_KJAVA_HPP
// In-kernel JVM compatibility layer: a class-file loader and bytecode
// interpreter for a practical subset of Java (see kjava.cpp).
//
// Loads a compiled .class file from the root filesystem and runs its
// `public static void main(String[])`. Supported: the constant pool
// (Utf8, Integer, Float, Long, Double, Class, String, NameAndType,
// Fieldref/Methodref/InterfaceMethodref), static and instance fields,
// static and special/virtual methods of the same class, integers, longs,
// floats, doubles, strings, arrays, control flow, arithmetic, the standard
// out/err print/println calls and System.exit.
//
// Not supported: classloading of other classes (java/lang/* natives are
// built in), interfaces, exceptions (athrow fails the run), reflection,
// threads, garbage collection (objects live for the program's duration).
namespace KTools {
// `java <App.class> [args...]` -- runs the main method of a class file
// from the root filesystem. Returns the process exit code (0 on success).
int java_main(int argc, const char* const* argv, void (*out)(const char* text));
} // namespace KTools
#endif
