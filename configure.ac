AC_PREREQ([2.69])

AC_INIT([vlcpdftools],[1.7.3],[vincenzolocicero68@gmail.com])

m4_define([vlcpdf_ver_major], [m4_bpatsubst(AC_PACKAGE_VERSION, [^\([0-9]+\)\..*], [\1])])
m4_define([vlcpdf_ver_minor], [m4_bpatsubst(AC_PACKAGE_VERSION, [^[0-9]+\.\([0-9]+\)\..*], [\1])])
m4_define([vlcpdf_ver_patch], [m4_bpatsubst(AC_PACKAGE_VERSION, [^[0-9]+\.[0-9]+\.\([0-9]+\).*], [\1])])

VLCPDF_VERSION_MAJOR=vlcpdf_ver_major
VLCPDF_VERSION_MINOR=vlcpdf_ver_minor
VLCPDF_VERSION_PATCH=vlcpdf_ver_patch

AC_SUBST([VLCPDF_VERSION_MAJOR])
AC_SUBST([VLCPDF_VERSION_MINOR])
AC_SUBST([VLCPDF_VERSION_PATCH])

AC_CONFIG_SRCDIR([src/vlcpdf_Api.c])
AC_CONFIG_FILES([Makefile src/Makefile src/vlcpdftools.h vlcpdftools.pc docs/vlcpdftools.1
                 examples/Makefile
                 examples/c/console/Makefile
                 examples/c/gtk4/Makefile
                 examples/cpp/console/Makefile
                 examples/java/Makefile])

AC_CONFIG_AUX_DIR([.])
AC_CONFIG_MACRO_DIRS([m4])

AM_INIT_AUTOMAKE([foreign subdir-objects])

AC_PROG_CC
AC_PROG_CXX
AC_PROG_INSTALL

dnl Shared and static library (Libtool). 'win32-dll' enables Windows DLLs.
LT_INIT([win32-dll])

PLATFORM_CRYPTO_LIBS=""
case "$host_os" in
  *mingw*|*cygwin*|*msys*)
    PLATFORM_CRYPTO_LIBS="-lbcrypt"
    ;;
esac
AC_SUBST([PLATFORM_CRYPTO_LIBS])

AC_ARG_ENABLE([debug],
    [AS_HELP_STRING([--enable-debug],
        [build with debugging symbols and without optimizations])],
    [enable_debug="$enableval"],
    [enable_debug=no])

AS_IF([test "x$enable_debug" != "xyes" &&
       test "x$enable_debug" != "xno"],
    [AC_MSG_ERROR([--enable-debug accepts only yes or no])])

AC_ARG_ENABLE([mytime],
    [AS_HELP_STRING([--enable-mytime],
        [enable the MYTIME execution-time instrumentation])],
    [enable_mytime="$enableval"],
    [enable_mytime=no])

AS_IF([test "x$enable_mytime" != "xyes" &&
       test "x$enable_mytime" != "xno"],
    [AC_MSG_ERROR([--enable-mytime accepts only yes or no])])

dnl Set optimization defaults only when the user did not supply CFLAGS.
AS_IF([test "x$ac_env_CFLAGS_set" != "xset"], [
    AS_IF([test "x$enable_debug" = "xyes"],
        [CFLAGS="-O0 -g"],
        [CFLAGS="-O3"])
])

AC_ARG_ENABLE([examples],
    [AS_HELP_STRING([--enable-examples],
        [also build the optional examples (GTK4 and C++); the console example is always built])],
    [enable_examples="$enableval"],
    [enable_examples=no])

AS_IF([test "x$enable_examples" != "xyes" &&
       test "x$enable_examples" != "xno"],
    [AC_MSG_ERROR([--enable-examples accepts only yes or no])])

have_gtk4=no
have_cxx=no
have_java=no
JNI_CPPFLAGS=""
AS_IF([test "x$enable_examples" = "xyes"], [
    PKG_CHECK_MODULES([GTK4], [gtk4 >= 4.0], [have_gtk4=yes],
        [AC_MSG_WARN([GTK4 not found: the GTK4 example will not be built])])
    AS_IF([test -n "$CXX" && $CXX --version >/dev/null 2>&1], [have_cxx=yes],
        [AC_MSG_WARN([no C++ compiler found: the C++ example will not be built])])
    AC_PATH_PROG([JAVAC], [javac])
    AC_PATH_PROG([JAVA], [java])
    AC_PATH_PROG([JAR], [jar])
    AS_IF([test -n "$JAVAC" && test -n "$JAVA" && test -n "$JAR"], [
        _java_home="$JAVA_HOME"
        AS_IF([test -z "$_java_home" || test ! -f "$_java_home/include/jni.h"], [
            _javac_real="$JAVAC"
            AS_IF([command -v readlink >/dev/null 2>&1], [
                _javac_real="`readlink -f "$JAVAC" 2>/dev/null || echo "$JAVAC"`"
            ])
            _java_home="`dirname "$_javac_real"`"
            _java_home="`dirname "$_java_home"`"
        ])
        AS_IF([test ! -f "$_java_home/include/jni.h" && test -f "/usr/lib/jvm/default-java/include/jni.h"], [
            _java_home="/usr/lib/jvm/default-java"
        ])
        AS_IF([test -f "$_java_home/include/jni.h"], [
            JNI_CPPFLAGS="-I$_java_home/include"
            for _jd in linux win32 darwin; do
                if test -f "$_java_home/include/$_jd/jni_md.h"; then
                    JNI_CPPFLAGS="$JNI_CPPFLAGS -I$_java_home/include/$_jd"
                    break
                fi
            done
            have_java=yes
        ])
    ])
    AS_IF([test "x$have_java" != "xyes"], [
        AC_MSG_WARN([JDK/JNI not found: the Java example will not be built])
    ])
])
AC_SUBST([JNI_CPPFLAGS])

AS_IF([test "x$have_gtk4" = "xyes" && test "x$GCC" = "xyes"], [
  _vlcpdf_c=""; for _f in $GTK4_CFLAGS; do case "$_f" in
    -I/usr/include|-I/usr/include/) _vlcpdf_c="$_vlcpdf_c $_f";; -I/*) _vlcpdf_c="$_vlcpdf_c -isystem ${_f#-I}";; *) _vlcpdf_c="$_vlcpdf_c $_f";;
  esac; done; GTK4_CFLAGS="${_vlcpdf_c# }"
])

AM_CONDITIONAL([ENABLE_EXAMPLES], [test "x$enable_examples" = "xyes"])
AM_CONDITIONAL([BUILD_EXAMPLE_GTK4], [test "x$have_gtk4" = "xyes"])
AM_CONDITIONAL([BUILD_EXAMPLE_CPP], [test "x$have_cxx" = "xyes"])
AM_CONDITIONAL([BUILD_EXAMPLE_JAVA], [test "x$have_java" = "xyes"])

AM_CONDITIONAL([DEBUG_BUILD], [test "x$enable_debug" = "xyes"])
AM_CONDITIONAL([SHOW_TIME], [test "x$enable_mytime" = "xyes"])

dnl On Windows a program that links the static library must define VLCPDF_STATIC
dnl (see vlcpdftools.h): without a DLL there is nothing to import.
AM_CONDITIONAL([VLCPDF_STATIC_ONLY], [test "x$enable_shared" = "xno"])

AC_CHECK_LIB([iconv], [libiconv_open], [LIBS="$LIBS -liconv"], [])

AC_OUTPUT
