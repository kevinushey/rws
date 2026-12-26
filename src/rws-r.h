#ifndef RWS_R_H
#define RWS_R_H

/*
 * What the library uses of R that every version from R 3.6 on has: its
 * types, and a list of its entry points and variables.
 *
 * The library includes none of R's headers and refers to none of R's
 * symbols. A program can then build it without R, and link it without R's
 * library: one that loads R while it runs, rather than being linked
 * against it, has nothing to resolve such references with. Every entry
 * point is instead looked up by name in the running R when the library is
 * initialized, and called through 'rws_r': see rws-compat.h. The macros at
 * the end of this file give each one R's name for it, so that the code
 * that calls R reads as it would with R's headers.
 *
 * The types and constants are R's own, as its headers have had them since
 * R 3.6. They are left out where R's headers came first, as in the glue of
 * the R package (init.c), and so are the macros: code that includes R's
 * headers is linked against R, and calls it directly.
 *
 * An entry point that some version from R 3.6 on lacks does not belong
 * here: it goes in rws-compat.c, with what stands in for it.
 */

#include <limits.h>
#include <stddef.h>
#include <stdint.h>

/* For a function that does not return, and for a pointer to one, which
   not every compiler can be told about. */
#if defined(__GNUC__) || defined(__clang__)
# define RWS_NORETURN __attribute__((noreturn))
# define RWS_R_NORETURN __attribute__((noreturn))
#elif defined(_MSC_VER)
# define RWS_NORETURN __declspec(noreturn)
# define RWS_R_NORETURN
#else
# define RWS_NORETURN
# define RWS_R_NORETURN
#endif

#ifndef R_INTERNALS_H_

/* The redirecting macros are wanted: see the end of this file. */
# define RWS_R_REDIRECT 1

/* <windows.h> defines these two as macros */
# undef FALSE
# undef TRUE
typedef enum { FALSE = 0, TRUE } Rboolean;

/* SEXP is the public header's to declare, for any program that is built
   without R's headers. */
# ifndef RWS_NO_R_HEADERS
#  define RWS_NO_R_HEADERS
# endif
# include "rws.h"

typedef unsigned int SEXPTYPE;

# define NILSXP 0
# define SYMSXP 1
# define LISTSXP 2
# define CLOSXP 3
# define ENVSXP 4
# define PROMSXP 5
# define LANGSXP 6
# define SPECIALSXP 7
# define BUILTINSXP 8
# define CHARSXP 9
# define LGLSXP 10
# define INTSXP 13
# define REALSXP 14
# define CPLXSXP 15
# define STRSXP 16
# define DOTSXP 17
# define VECSXP 19
# define EXPRSXP 20
# define BCODESXP 21
# define EXTPTRSXP 22
# define WEAKREFSXP 23
# define RAWSXP 24
# define S4SXP 25

# if SIZE_MAX > 0xffffffff
typedef ptrdiff_t R_xlen_t;
#  define R_XLEN_T_MAX 4503599627370496
# else
typedef int R_xlen_t;
#  define R_XLEN_T_MAX INT_MAX
# endif

typedef unsigned char Rbyte;

typedef struct {
  double r;
  double i;
} Rcomplex;

typedef struct {
  SEXP ptr;
} R_altrep_class_t;

typedef int PROTECT_INDEX;

typedef enum {
  CE_NATIVE = 0,
  CE_UTF8 = 1,
  CE_LATIN1 = 2,
  CE_BYTES = 3,
  CE_SYMBOL = 5,
  CE_ANY = 99
} cetype_t;

/* ---- streams of R's serialization ---- */

typedef void* R_pstream_data_t;

typedef enum {
  R_pstream_any_format,
  R_pstream_ascii_format,
  R_pstream_binary_format,
  R_pstream_xdr_format,
  R_pstream_asciihex_format
} R_pstream_format_t;

typedef struct R_outpstream_st* R_outpstream_t;
struct R_outpstream_st {
  R_pstream_data_t data;
  R_pstream_format_t type;
  int version;
  void (*OutChar)(R_outpstream_t, int);
  void (*OutBytes)(R_outpstream_t, void*, int);
  SEXP (*OutPersistHookFunc)(SEXP, SEXP);
  SEXP OutPersistHookData;
};

typedef struct R_inpstream_st* R_inpstream_t;
# define R_CODESET_MAX 63
struct R_inpstream_st {
  R_pstream_data_t data;
  R_pstream_format_t type;
  int (*InChar)(R_inpstream_t);
  void (*InBytes)(R_inpstream_t, void*, int);
  SEXP (*InPersistHookFunc)(SEXP, SEXP);
  SEXP InPersistHookData;
  char native_encoding[R_CODESET_MAX + 1];
  void* nat2nat_obj;
  void* nat2utf8_obj;
};

/* ---- what R's headers define in terms of its entry points ---- */

# define PROTECT(s) Rf_protect(s)
# define UNPROTECT(n) Rf_unprotect(n)
# define PROTECT_WITH_INDEX(x, i) R_ProtectWithIndex(x, i)
# define REPROTECT(x, i) R_Reprotect(x, i)
# define R_SUBTYPE_INIT(x) { x }
# define CHAR(x) R_CHAR(x)
# define NA_INTEGER R_NaInt
# define NA_STRING R_NaString

#endif /* R_INTERNALS_H_ */

/*
 * R's entry points: the type each returns, its name, and its parameters.
 *
 * A macro that this is expanded with may use the name only as an operand
 * of '#' or '##'. Anywhere else the name would be replaced, by the macro
 * of that name at the end of this file or by one of R's headers.
 */
#define RWS_R_FUNCTIONS(X)                                                        \
  /* objects of any type */                                                       \
  X(int, TYPEOF, (SEXP))                                                          \
  X(void, MARK_NOT_MUTABLE, (SEXP))                                               \
  X(SEXP, Rf_GetOption1, (SEXP))                                                  \
  X(SEXP, Rf_getAttrib, (SEXP, SEXP))                                             \
  X(SEXP, Rf_setAttrib, (SEXP, SEXP, SEXP))                                       \
  X(SEXP, Rf_coerceVector, (SEXP, SEXPTYPE))                                      \
  X(Rcomplex, Rf_asComplex, (SEXP))                                               \
  X(Rboolean, Rf_inherits, (SEXP, const char*))                                   \
  X(SEXP, Rf_shallow_duplicate, (SEXP))                                           \
  X(void, SHALLOW_DUPLICATE_ATTRIB, (SEXP, SEXP))                                 \
  X(Rboolean, R_compute_identical, (SEXP, SEXP, int))                             \
  X(const char*, Rf_type2char, (SEXPTYPE))                                        \
  X(Rboolean, Rf_isFunction, (SEXP))                                              \
  X(Rboolean, Rf_isNumeric, (SEXP))                                               \
  X(Rboolean, Rf_isVectorAtomic, (SEXP))                                          \
                                                                                  \
  /* memory */                                                                    \
  X(SEXP, Rf_protect, (SEXP))                                                     \
  X(void, Rf_unprotect, (int))                                                    \
  X(void, R_ProtectWithIndex, (SEXP, PROTECT_INDEX*))                             \
  X(void, R_Reprotect, (SEXP, PROTECT_INDEX))                                     \
  X(void, R_PreserveObject, (SEXP))                                               \
  X(void, R_ReleaseObject, (SEXP))                                                \
                                                                                  \
  /* vectors */                                                                   \
  X(SEXP, Rf_allocVector, (SEXPTYPE, R_xlen_t))                                   \
  X(int, LENGTH, (SEXP))                                                          \
  X(R_xlen_t, Rf_xlength, (SEXP))                                                 \
  X(R_xlen_t, XLENGTH, (SEXP))                                                    \
  X(const void*, DATAPTR_RO, (SEXP))                                              \
  X(int*, LOGICAL, (SEXP))                                                        \
  X(int*, INTEGER, (SEXP))                                                        \
  X(int, INTEGER_ELT, (SEXP, R_xlen_t))                                           \
  X(double*, REAL, (SEXP))                                                        \
  X(Rcomplex*, COMPLEX, (SEXP))                                                   \
  X(Rbyte*, RAW, (SEXP))                                                          \
  X(SEXP, STRING_ELT, (SEXP, R_xlen_t))                                           \
  X(void, SET_STRING_ELT, (SEXP, R_xlen_t, SEXP))                                 \
  X(const SEXP*, STRING_PTR_RO, (SEXP))                                           \
  X(SEXP, VECTOR_ELT, (SEXP, R_xlen_t))                                           \
  X(SEXP, SET_VECTOR_ELT, (SEXP, R_xlen_t, SEXP))                                 \
  X(SEXP, Rf_ScalarLogical, (int))                                                \
  X(SEXP, Rf_ScalarInteger, (int))                                                \
  X(SEXP, Rf_ScalarString, (SEXP))                                                \
  X(SEXP, Rf_mkString, (const char*))                                             \
                                                                                  \
  /* strings and symbols */                                                       \
  X(const char*, R_CHAR, (SEXP))                                                  \
  X(const char*, Rf_translateChar, (SEXP))                                        \
  X(cetype_t, Rf_getCharCE, (SEXP))                                               \
  X(SEXP, Rf_mkCharLenCE, (const char*, int, cetype_t))                           \
  X(SEXP, Rf_install, (const char*))                                              \
  X(SEXP, Rf_installTrChar, (SEXP))                                               \
  X(SEXP, PRINTNAME, (SEXP))                                                      \
  X(void*, Riconv_open, (const char*, const char*))                               \
  X(size_t, Riconv, (void*, const char**, size_t*, char**, size_t*))              \
  X(int, Riconv_close, (void*))                                                   \
  X(void, R_orderVector1, (int*, int, SEXP, Rboolean, Rboolean))                  \
                                                                                  \
  /* pairlists and calls */                                                       \
  X(SEXP, Rf_cons, (SEXP, SEXP))                                                  \
  X(SEXP, Rf_lcons, (SEXP, SEXP))                                                 \
  X(SEXP, Rf_lang1, (SEXP))                                                       \
  X(SEXP, Rf_lang2, (SEXP, SEXP))                                                 \
  X(SEXP, Rf_lang3, (SEXP, SEXP, SEXP))                                           \
  X(SEXP, Rf_lang4, (SEXP, SEXP, SEXP, SEXP))                                     \
  X(SEXP, CAR, (SEXP))                                                            \
  X(SEXP, CDR, (SEXP))                                                            \
  X(SEXP, CADR, (SEXP))                                                           \
  X(SEXP, CDDR, (SEXP))                                                           \
  X(SEXP, TAG, (SEXP))                                                            \
  X(SEXP, SETCAR, (SEXP, SEXP))                                                   \
  X(SEXP, SETCDR, (SEXP, SEXP))                                                   \
  X(void, SET_TAG, (SEXP, SEXP))                                                  \
                                                                                  \
  /* environments and bindings */                                                 \
  X(void, Rf_defineVar, (SEXP, SEXP, SEXP))                                       \
  X(R_xlen_t, Rf_any_duplicated, (SEXP, Rboolean))                                \
  X(SEXP, Rf_match, (SEXP, SEXP, int))                                            \
  X(SEXP, R_lsInternal3, (SEXP, Rboolean, Rboolean))                              \
  X(Rboolean, R_BindingIsActive, (SEXP, SEXP))                                    \
  X(Rboolean, R_BindingIsLocked, (SEXP, SEXP))                                    \
  X(void, R_LockBinding, (SEXP, SEXP))                                            \
  X(void, R_unLockBinding, (SEXP, SEXP))                                          \
  X(void, R_MakeActiveBinding, (SEXP, SEXP, SEXP))                                \
  X(Rboolean, R_EnvironmentIsLocked, (SEXP))                                      \
  X(void, R_LockEnvironment, (SEXP, Rboolean))                                    \
  X(Rboolean, R_IsNamespaceEnv, (SEXP))                                           \
  X(SEXP, R_NamespaceEnvSpec, (SEXP))                                             \
  X(Rboolean, R_IsPackageEnv, (SEXP))                                             \
  X(SEXP, R_PackageEnvName, (SEXP))                                               \
                                                                                  \
  /* other objects */                                                             \
  X(SEXP, R_BytecodeExpr, (SEXP))                                                 \
  X(SEXP, R_MakeExternalPtr, (void*, SEXP, SEXP))                                 \
  X(void*, R_ExternalPtrAddr, (SEXP))                                             \
  X(SEXP, R_ExternalPtrTag, (SEXP))                                               \
  X(SEXP, R_ExternalPtrProtected, (SEXP))                                         \
  X(void, R_SetExternalPtrTag, (SEXP, SEXP))                                      \
  X(void, R_SetExternalPtrProtected, (SEXP, SEXP))                                \
  X(SEXP, R_MakeWeakRef, (SEXP, SEXP, SEXP, Rboolean))                            \
  X(SEXP, Rf_allocS4Object, (void))                                               \
  X(SEXP, Rf_asS4, (SEXP, Rboolean, int))                                         \
  X(Rboolean, Rf_isS4, (SEXP))                                                    \
  X(Rboolean, Rf_isObject, (SEXP))                                                \
  X(SEXP, R_do_slot_assign, (SEXP, SEXP, SEXP))                                   \
  X(int, ALTREP, (SEXP))                                                          \
  X(SEXP, ALTREP_CLASS, (SEXP))                                                   \
  X(SEXP, R_altrep_data1, (SEXP))                                                 \
  X(SEXP, R_altrep_data2, (SEXP))                                                 \
  X(void, R_set_altrep_data1, (SEXP, SEXP))                                       \
  X(void, R_set_altrep_data2, (SEXP, SEXP))                                       \
  X(SEXP, R_new_altrep, (R_altrep_class_t, SEXP, SEXP))                           \
                                                                                  \
  /* R's serialization */                                                         \
  X(                                                                              \
    void,                                                                         \
    R_InitOutPStream,                                                             \
    (                                                                             \
      R_outpstream_t,                                                             \
      R_pstream_data_t,                                                           \
      R_pstream_format_t,                                                         \
      int,                                                                        \
      void (*)(R_outpstream_t, int),                                              \
      void (*)(R_outpstream_t, void*, int),                                       \
      SEXP (*)(SEXP, SEXP),                                                       \
      SEXP                                                                        \
    )                                                                             \
  )                                                                               \
  X(                                                                              \
    void,                                                                         \
    R_InitInPStream,                                                              \
    (                                                                             \
      R_inpstream_t,                                                              \
      R_pstream_data_t,                                                           \
      R_pstream_format_t,                                                         \
      int (*)(R_inpstream_t),                                                     \
      void (*)(R_inpstream_t, void*, int),                                        \
      SEXP (*)(SEXP, SEXP),                                                       \
      SEXP                                                                        \
    )                                                                             \
  )                                                                               \
  X(void, R_Serialize, (SEXP, R_outpstream_t))                                    \
  X(SEXP, R_Unserialize, (R_inpstream_t))                                         \
                                                                                  \
  /* arithmetic; the first two are Fortran routines, named as its compilers do */ \
  X(void, dqrdc2_, (double*, int*, int*, int*, double*, int*, double*, int*, double*))\
  X(void, dqrqy_, (double*, int*, int*, double*, double*, int*, double*))         \
  X(double, R_pow, (double, double))                                              \
                                                                                  \
  /* evaluation, errors and interrupts */                                         \
  X(SEXP, Rf_eval, (SEXP, SEXP))                                                  \
  X(RWS_R_NORETURN void, Rf_error, (const char*, ...))                            \
  X(void, Rf_warning, (const char*, ...))                                         \
  X(                                                                              \
    SEXP,                                                                         \
    R_UnwindProtect,                                                              \
    (SEXP (*)(void*), void*, void (*)(void*, Rboolean), void*, SEXP)              \
  )                                                                               \
  X(                                                                              \
    SEXP,                                                                         \
    R_tryCatch,                                                                   \
    (SEXP (*)(void*), void*, SEXP, SEXP (*)(SEXP, void*), void*, void (*)(void*), void*) \
  )                                                                               \
  X(void, R_CheckUserInterrupt, (void))                                           \
  X(void, Rf_onintr, (void))                                                      \
  X(void, R_CheckStack, (void))

/*
 * R's variables: the type and name of each. None changes once R has
 * started, so 'rws_r' holds the value of each and not where it is.
 */
#define RWS_R_VARIABLES(X) \
  X(SEXP, R_NilValue)      \
  X(SEXP, R_UnboundValue)  \
  X(SEXP, R_MissingArg)    \
  X(SEXP, R_GlobalEnv)     \
  X(SEXP, R_EmptyEnv)      \
  X(SEXP, R_BaseEnv)       \
  X(SEXP, R_BaseNamespace) \
  X(SEXP, R_NamesSymbol)   \
  X(SEXP, R_ClassSymbol)   \
  X(SEXP, R_DimSymbol)     \
  X(SEXP, R_RowNamesSymbol) \
  X(SEXP, R_TspSymbol)     \
  X(SEXP, R_NamespaceEnvSymbol) \
  X(SEXP, R_SpecSymbol)    \
  X(SEXP, R_BlankScalarString) \
  X(SEXP, R_NaString)      \
  X(int, R_NaInt)

/* The members of 'rws_r' that hold them, each named 'r_' and R's name. */
#define RWS_R_FUNCTION_MEMBER(type, name, parameters) type (*r_##name) parameters;
#define RWS_R_VARIABLE_MEMBER(type, name) type r_##name;

#ifdef RWS_R_REDIRECT

/*
 * R's name for each of the above, as that member of 'rws_r'. One that is
 * missing here leaves its name undeclared, which does not compile. That is
 * what Rf_error() is left out for: the library's errors have classes, which
 * rws_raise() gives them.
 */
# define TYPEOF rws_r.r_TYPEOF
# define MARK_NOT_MUTABLE rws_r.r_MARK_NOT_MUTABLE
# define Rf_GetOption1 rws_r.r_Rf_GetOption1
# define Rf_getAttrib rws_r.r_Rf_getAttrib
# define Rf_setAttrib rws_r.r_Rf_setAttrib
# define Rf_coerceVector rws_r.r_Rf_coerceVector
# define Rf_asComplex rws_r.r_Rf_asComplex
# define Rf_inherits rws_r.r_Rf_inherits
# define Rf_shallow_duplicate rws_r.r_Rf_shallow_duplicate
# define SHALLOW_DUPLICATE_ATTRIB rws_r.r_SHALLOW_DUPLICATE_ATTRIB
# define R_compute_identical rws_r.r_R_compute_identical
# define Rf_type2char rws_r.r_Rf_type2char
# define Rf_isFunction rws_r.r_Rf_isFunction
# define Rf_isNumeric rws_r.r_Rf_isNumeric
# define Rf_isVectorAtomic rws_r.r_Rf_isVectorAtomic

# define Rf_protect rws_r.r_Rf_protect
# define Rf_unprotect rws_r.r_Rf_unprotect
# define R_ProtectWithIndex rws_r.r_R_ProtectWithIndex
# define R_Reprotect rws_r.r_R_Reprotect
# define R_PreserveObject rws_r.r_R_PreserveObject
# define R_ReleaseObject rws_r.r_R_ReleaseObject

# define Rf_allocVector rws_r.r_Rf_allocVector
# define LENGTH rws_r.r_LENGTH
# define Rf_xlength rws_r.r_Rf_xlength
# define XLENGTH rws_r.r_XLENGTH
# define DATAPTR_RO rws_r.r_DATAPTR_RO
# define LOGICAL rws_r.r_LOGICAL
# define INTEGER rws_r.r_INTEGER
# define INTEGER_ELT rws_r.r_INTEGER_ELT
# define REAL rws_r.r_REAL
# define COMPLEX rws_r.r_COMPLEX
# define RAW rws_r.r_RAW
# define STRING_ELT rws_r.r_STRING_ELT
# define SET_STRING_ELT rws_r.r_SET_STRING_ELT
# define STRING_PTR_RO rws_r.r_STRING_PTR_RO
# define VECTOR_ELT rws_r.r_VECTOR_ELT
# define SET_VECTOR_ELT rws_r.r_SET_VECTOR_ELT
# define Rf_ScalarLogical rws_r.r_Rf_ScalarLogical
# define Rf_ScalarInteger rws_r.r_Rf_ScalarInteger
# define Rf_ScalarString rws_r.r_Rf_ScalarString
# define Rf_mkString rws_r.r_Rf_mkString

# define R_CHAR rws_r.r_R_CHAR
# define Rf_translateChar rws_r.r_Rf_translateChar
# define Rf_getCharCE rws_r.r_Rf_getCharCE
# define Rf_mkCharLenCE rws_r.r_Rf_mkCharLenCE
# define Rf_install rws_r.r_Rf_install
# define Rf_installTrChar rws_r.r_Rf_installTrChar
# define PRINTNAME rws_r.r_PRINTNAME
# define Riconv_open rws_r.r_Riconv_open
# define Riconv rws_r.r_Riconv
# define Riconv_close rws_r.r_Riconv_close
# define R_orderVector1 rws_r.r_R_orderVector1

# define Rf_cons rws_r.r_Rf_cons
# define Rf_lcons rws_r.r_Rf_lcons
# define Rf_lang1 rws_r.r_Rf_lang1
# define Rf_lang2 rws_r.r_Rf_lang2
# define Rf_lang3 rws_r.r_Rf_lang3
# define Rf_lang4 rws_r.r_Rf_lang4
# define CAR rws_r.r_CAR
# define CDR rws_r.r_CDR
# define CADR rws_r.r_CADR
# define CDDR rws_r.r_CDDR
# define TAG rws_r.r_TAG
# define SETCAR rws_r.r_SETCAR
# define SETCDR rws_r.r_SETCDR
# define SET_TAG rws_r.r_SET_TAG

# define Rf_defineVar rws_r.r_Rf_defineVar
# define Rf_any_duplicated rws_r.r_Rf_any_duplicated
# define Rf_match rws_r.r_Rf_match
# define R_lsInternal3 rws_r.r_R_lsInternal3
# define R_BindingIsActive rws_r.r_R_BindingIsActive
# define R_BindingIsLocked rws_r.r_R_BindingIsLocked
# define R_LockBinding rws_r.r_R_LockBinding
# define R_unLockBinding rws_r.r_R_unLockBinding
# define R_MakeActiveBinding rws_r.r_R_MakeActiveBinding
# define R_EnvironmentIsLocked rws_r.r_R_EnvironmentIsLocked
# define R_LockEnvironment rws_r.r_R_LockEnvironment
# define R_IsNamespaceEnv rws_r.r_R_IsNamespaceEnv
# define R_NamespaceEnvSpec rws_r.r_R_NamespaceEnvSpec
# define R_IsPackageEnv rws_r.r_R_IsPackageEnv
# define R_PackageEnvName rws_r.r_R_PackageEnvName

# define R_BytecodeExpr rws_r.r_R_BytecodeExpr
# define R_MakeExternalPtr rws_r.r_R_MakeExternalPtr
# define R_ExternalPtrAddr rws_r.r_R_ExternalPtrAddr
# define R_ExternalPtrTag rws_r.r_R_ExternalPtrTag
# define R_ExternalPtrProtected rws_r.r_R_ExternalPtrProtected
# define R_SetExternalPtrTag rws_r.r_R_SetExternalPtrTag
# define R_SetExternalPtrProtected rws_r.r_R_SetExternalPtrProtected
# define R_MakeWeakRef rws_r.r_R_MakeWeakRef
# define Rf_allocS4Object rws_r.r_Rf_allocS4Object
# define Rf_asS4 rws_r.r_Rf_asS4
# define Rf_isS4 rws_r.r_Rf_isS4
# define Rf_isObject rws_r.r_Rf_isObject
# define R_do_slot_assign rws_r.r_R_do_slot_assign
# define ALTREP rws_r.r_ALTREP
# define ALTREP_CLASS rws_r.r_ALTREP_CLASS
# define R_altrep_data1 rws_r.r_R_altrep_data1
# define R_altrep_data2 rws_r.r_R_altrep_data2
# define R_set_altrep_data1 rws_r.r_R_set_altrep_data1
# define R_set_altrep_data2 rws_r.r_R_set_altrep_data2
# define R_new_altrep rws_r.r_R_new_altrep

# define R_InitOutPStream rws_r.r_R_InitOutPStream
# define R_InitInPStream rws_r.r_R_InitInPStream
# define R_Serialize rws_r.r_R_Serialize
# define R_Unserialize rws_r.r_R_Unserialize

# define dqrdc2_ rws_r.r_dqrdc2_
# define dqrqy_ rws_r.r_dqrqy_
# define R_pow rws_r.r_R_pow

# define Rf_eval rws_r.r_Rf_eval
# define Rf_warning rws_r.r_Rf_warning
# define R_UnwindProtect rws_r.r_R_UnwindProtect
# define R_tryCatch rws_r.r_R_tryCatch
# define R_CheckUserInterrupt rws_r.r_R_CheckUserInterrupt
# define Rf_onintr rws_r.r_Rf_onintr
# define R_CheckStack rws_r.r_R_CheckStack

# define R_NilValue rws_r.r_R_NilValue
# define R_UnboundValue rws_r.r_R_UnboundValue
# define R_MissingArg rws_r.r_R_MissingArg
# define R_GlobalEnv rws_r.r_R_GlobalEnv
# define R_EmptyEnv rws_r.r_R_EmptyEnv
# define R_BaseEnv rws_r.r_R_BaseEnv
# define R_BaseNamespace rws_r.r_R_BaseNamespace
# define R_NamesSymbol rws_r.r_R_NamesSymbol
# define R_ClassSymbol rws_r.r_R_ClassSymbol
# define R_DimSymbol rws_r.r_R_DimSymbol
# define R_RowNamesSymbol rws_r.r_R_RowNamesSymbol
# define R_TspSymbol rws_r.r_R_TspSymbol
# define R_NamespaceEnvSymbol rws_r.r_R_NamespaceEnvSymbol
# define R_SpecSymbol rws_r.r_R_SpecSymbol
# define R_BlankScalarString rws_r.r_R_BlankScalarString
# define R_NaString rws_r.r_R_NaString
# define R_NaInt rws_r.r_R_NaInt

#endif /* RWS_R_REDIRECT */

#endif /* RWS_R_H */
