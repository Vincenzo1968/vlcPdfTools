/*    Copyright (C) 2026 Vincenzo Lo Cicero

Author: Vincenzo Lo Cicero.
e-mail: vincenzolocicero68@gmail.com

This file is part of vlcpdftools.

vlcpdftools is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any side version.

vlcpdftools is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
GNU General Public License for details.

You should have received a copy of the GNU General Public License
along with vlcpdftools. If not, see <http://www.gnu.org/licenses/>. */

#include <jni.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "vlcpdftools.h"

typedef struct tagJniCtx
{
	vlcpdf_Context *ctx;
	JavaVM *jvm;
	jobject jFileStartCb;
	jmethodID mFileStart;
	jobject jPageTextCb;
	jmethodID mPageText;
	jobject jWordFoundCb;
	jmethodID mWordFound;
	jobject jMessageCb;
	jmethodID mMessage;
} JniCtx;

typedef struct tagJniSyncCb
{
	JNIEnv *env;
	jobject cb;
	jmethodID mid;
} JniSyncCb;

static char *JniDupBytesAsCStr(JNIEnv *env, jbyteArray arr)
{
	jsize len;
	char *buf;

	if (NULL == arr)
		return NULL;
	len = (*env)->GetArrayLength(env, arr);
	if (len < 0)
		return NULL;
	buf = (char *)malloc((size_t)len + 1);
	if (NULL == buf)
		return NULL;
	if (len > 0)
		(*env)->GetByteArrayRegion(env, arr, 0, len, (jbyte *)buf);
	buf[len] = '\0';
	return buf;
}

static jbyteArray JniNewBytes(JNIEnv *env, const void *data, size_t len)
{
	jbyteArray arr;

	if (len > (size_t)0x7fffffff)
		return NULL;
	arr = (*env)->NewByteArray(env, (jsize)len);
	if (NULL != arr && len > 0 && NULL != data)
		(*env)->SetByteArrayRegion(env, arr, 0, (jsize)len, (const jbyte *)data);
	return arr;
}

static jbyteArray JniNewCStrBytes(JNIEnv *env, const char *s)
{
	if (NULL == s)
		return JniNewBytes(env, "", 0);
	return JniNewBytes(env, s, strlen(s));
}

static JNIEnv *JniGetEnv(JavaVM *jvm)
{
	JNIEnv *env = NULL;

	if (NULL == jvm)
		return NULL;
	if ((*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_8) != JNI_OK)
		return NULL;
	return env;
}

static void VLCPDF_CALL JniOnFileStart(void *user, const char *file)
{
	JniCtx *jc = (JniCtx *)user;
	JNIEnv *env = JniGetEnv(jc->jvm);
	jbyteArray jf;

	if (NULL == env || NULL == jc->jFileStartCb || (*env)->ExceptionCheck(env))
		return;
	if ((*env)->PushLocalFrame(env, 8) < 0)
		return;
	jf = JniNewCStrBytes(env, file);
	if (NULL != jf)
		(*env)->CallVoidMethod(env, jc->jFileStartCb, jc->mFileStart, jf);
	(*env)->PopLocalFrame(env, NULL);
}

static int VLCPDF_CALL JniOnPageText(void *user, const char *file, int32_t page, const char *text, size_t len)
{
	JniCtx *jc = (JniCtx *)user;
	JNIEnv *env = JniGetEnv(jc->jvm);
	jbyteArray jf;
	jbyteArray jt;
	jboolean cont;

	if (NULL == env || NULL == jc->jPageTextCb || (*env)->ExceptionCheck(env))
		return 1;
	if ((*env)->PushLocalFrame(env, 8) < 0)
		return 1;
	jf = JniNewCStrBytes(env, file);
	jt = JniNewBytes(env, text, len);
	if (NULL == jf || NULL == jt)
	{
		(*env)->PopLocalFrame(env, NULL);
		return 1;
	}
	cont = (*env)->CallBooleanMethod(env, jc->jPageTextCb, jc->mPageText, jf, (jint)page, jt);
	if ((*env)->ExceptionCheck(env))
		cont = JNI_FALSE;
	(*env)->PopLocalFrame(env, NULL);
	return (cont == JNI_TRUE) ? 0 : 1;
}

static int VLCPDF_CALL JniOnWordFound(void *user, const char *file, int32_t page, const char *word)
{
	JniCtx *jc = (JniCtx *)user;
	JNIEnv *env = JniGetEnv(jc->jvm);
	jbyteArray jf;
	jbyteArray jw;
	jboolean cont;

	if (NULL == env || NULL == jc->jWordFoundCb || (*env)->ExceptionCheck(env))
		return 1;
	if ((*env)->PushLocalFrame(env, 8) < 0)
		return 1;
	jf = JniNewCStrBytes(env, file);
	jw = JniNewCStrBytes(env, word);
	if (NULL == jf || NULL == jw)
	{
		(*env)->PopLocalFrame(env, NULL);
		return 1;
	}
	cont = (*env)->CallBooleanMethod(env, jc->jWordFoundCb, jc->mWordFound, jf, (jint)page, jw);
	if ((*env)->ExceptionCheck(env))
		cont = JNI_FALSE;
	(*env)->PopLocalFrame(env, NULL);
	return (cont == JNI_TRUE) ? 0 : 1;
}

static void VLCPDF_CALL JniOnMessage(void *user, vlcpdf_MessageLevel level, const char *file, const char *msg)
{
	JniCtx *jc = (JniCtx *)user;
	JNIEnv *env = JniGetEnv(jc->jvm);
	jbyteArray jf;
	jbyteArray jm;

	if (NULL == env || NULL == jc->jMessageCb || (*env)->ExceptionCheck(env))
		return;
	if ((*env)->PushLocalFrame(env, 8) < 0)
		return;
	jf = JniNewCStrBytes(env, file);
	jm = JniNewCStrBytes(env, msg);
	if (NULL != jf && NULL != jm)
		(*env)->CallVoidMethod(env, jc->jMessageCb, jc->mMessage, (jint)level, jf, jm);
	(*env)->PopLocalFrame(env, NULL);
}

static int VLCPDF_CALL JniOnExtractedWord(void *user, const char *file, const char *word, uint32_t count)
{
	JniSyncCb *sc = (JniSyncCb *)user;
	JNIEnv *env = sc->env;
	jbyteArray jf;
	jbyteArray jw;
	jboolean cont;

	if ((*env)->ExceptionCheck(env))
		return 1;
	if ((*env)->PushLocalFrame(env, 8) < 0)
		return 1;
	jf = JniNewCStrBytes(env, file);
	jw = JniNewCStrBytes(env, word);
	if (NULL == jf || NULL == jw)
	{
		(*env)->PopLocalFrame(env, NULL);
		return 1;
	}
	cont = (*env)->CallBooleanMethod(env, sc->cb, sc->mid, jf, jw, (jlong)count);
	if ((*env)->ExceptionCheck(env))
		cont = JNI_FALSE;
	(*env)->PopLocalFrame(env, NULL);
	return (cont == JNI_TRUE) ? 0 : 1;
}

static int VLCPDF_CALL JniOnObjectData(void *user, const char *file, int32_t objNum, int32_t isStream, const unsigned char *data, size_t len)
{
	JniSyncCb *sc = (JniSyncCb *)user;
	JNIEnv *env = sc->env;
	jbyteArray jf;
	jbyteArray jd;
	jboolean cont;

	if ((*env)->ExceptionCheck(env))
		return 0;
	if ((*env)->PushLocalFrame(env, 8) < 0)
		return 0;
	jf = JniNewCStrBytes(env, file);
	jd = JniNewBytes(env, data, len);
	if (NULL == jf || NULL == jd)
	{
		(*env)->PopLocalFrame(env, NULL);
		return 0;
	}
	cont = (*env)->CallBooleanMethod(env, sc->cb, sc->mid, jf, (jint)objNum, (jboolean)(isStream != 0), jd);
	if ((*env)->ExceptionCheck(env))
		cont = JNI_FALSE;
	(*env)->PopLocalFrame(env, NULL);
	return (cont == JNI_TRUE) ? 1 : 0;
}

static int VLCPDF_CALL JniOnQdfData(void *user, const char *file, const unsigned char *data, size_t len)
{
	JniSyncCb *sc = (JniSyncCb *)user;
	JNIEnv *env = sc->env;
	jbyteArray jf;
	jbyteArray jd;
	jboolean cont;

	if ((*env)->ExceptionCheck(env))
		return 0;
	if ((*env)->PushLocalFrame(env, 8) < 0)
		return 0;
	jf = JniNewCStrBytes(env, file);
	jd = JniNewBytes(env, data, len);
	if (NULL == jf || NULL == jd)
	{
		(*env)->PopLocalFrame(env, NULL);
		return 0;
	}
	cont = (*env)->CallBooleanMethod(env, sc->cb, sc->mid, jf, jd);
	if ((*env)->ExceptionCheck(env))
		cont = JNI_FALSE;
	(*env)->PopLocalFrame(env, NULL);
	return (cont == JNI_TRUE) ? 1 : 0;
}

static int VLCPDF_CALL JniOnImageData(void *user, const char *file, const vlcpdf_ImageInfo *info, const unsigned char *data, size_t len)
{
	JniSyncCb *sc = (JniSyncCb *)user;
	JNIEnv *env = sc->env;
	jbyteArray jf, jcs, jenc, jext, jd;
	jboolean cont;

	if (NULL == info || (*env)->ExceptionCheck(env))
		return 0;
	if ((*env)->PushLocalFrame(env, 12) < 0)
		return 0;
	jf = JniNewCStrBytes(env, file);
	jcs = JniNewCStrBytes(env, info->color_space);
	jenc = JniNewCStrBytes(env, info->encoding);
	jext = JniNewCStrBytes(env, info->suggested_ext);
	jd = JniNewBytes(env, data, len);
	if (NULL == jf || NULL == jcs || NULL == jenc || NULL == jext || NULL == jd)
	{
		(*env)->PopLocalFrame(env, NULL);
		return 0;
	}
	cont = (*env)->CallBooleanMethod(
		env, sc->cb, sc->mid, jf,
		(jint)info->page_number, (jint)info->image_index,
		(jint)info->obj_num, (jint)info->obj_gen, (jboolean)(info->is_inline != 0),
		(jint)info->image_type, (jint)info->width, (jint)info->height,
		(jint)info->components, (jint)info->bits_per_component, (jboolean)(info->interpolated != 0),
		(jdouble)info->x_ppi, (jdouble)info->y_ppi, (jlong)info->encoded_size,
		jcs, jenc, jext, jd);
	if ((*env)->ExceptionCheck(env))
		cont = JNI_FALSE;
	(*env)->PopLocalFrame(env, NULL);
	return (cont == JNI_TRUE) ? 1 : 0;
}

static void JniClearGlobalRef(JNIEnv *env, jobject *pRef)
{
	if (NULL != *pRef)
	{
		(*env)->DeleteGlobalRef(env, *pRef);
		*pRef = NULL;
	}
}

JNIEXPORT jbyteArray JNICALL Java_VlcPdfTools_nativeGetVersion(JNIEnv *env, jclass cls)
{
	(void)cls;
	return JniNewCStrBytes(env, vlcpdf_GetVersion());
}

JNIEXPORT jintArray JNICALL Java_VlcPdfTools_nativeGetVersionNumbers(JNIEnv *env, jclass cls)
{
	int32_t maj = 0, min = 0, pat = 0;
	jint buf[3];
	jintArray arr;

	(void)cls;
	vlcpdf_GetVersionNumbers(&maj, &min, &pat);
	buf[0] = (jint)maj;
	buf[1] = (jint)min;
	buf[2] = (jint)pat;
	arr = (*env)->NewIntArray(env, 3);
	if (NULL != arr)
		(*env)->SetIntArrayRegion(env, arr, 0, 3, buf);
	return arr;
}

JNIEXPORT jboolean JNICALL Java_VlcPdfTools_nativeIsCompatible(JNIEnv *env, jclass cls, jint maj, jint min, jint pat)
{
	(void)env;
	(void)cls;
	return vlcpdf_IsCompatible((int32_t)maj, (int32_t)min, (int32_t)pat) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jbyteArray JNICALL Java_VlcPdfTools_nativeStatusString(JNIEnv *env, jclass cls, jint status)
{
	(void)cls;
	return JniNewCStrBytes(env, vlcpdf_StatusString((vlcpdf_Status)status));
}

JNIEXPORT jint JNICALL Java_VlcPdfTools_nativeInit(JNIEnv *env, jclass cls)
{
	(void)env;
	(void)cls;
	return (jint)vlcpdf_Init();
}

JNIEXPORT void JNICALL Java_VlcPdfTools_nativeShutdown(JNIEnv *env, jclass cls)
{
	(void)env;
	(void)cls;
	vlcpdf_Shutdown();
}

JNIEXPORT jlong JNICALL Java_VlcPdfTools_nativeCreateContext(JNIEnv *env, jclass cls)
{
	JniCtx *jc;

	(void)cls;
	jc = (JniCtx *)calloc(1, sizeof(JniCtx));
	if (NULL == jc)
		return 0;
	if ((*env)->GetJavaVM(env, &jc->jvm) != 0)
	{
		free(jc);
		return 0;
	}
	jc->ctx = vlcpdf_CreateContext();
	if (NULL == jc->ctx)
	{
		free(jc);
		return 0;
	}
	return (jlong)(intptr_t)jc;
}

JNIEXPORT void JNICALL Java_VlcPdfTools_nativeDestroyContext(JNIEnv *env, jclass cls, jlong handle)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;

	(void)cls;
	if (NULL == jc)
		return;
	vlcpdf_DestroyContext(jc->ctx);
	JniClearGlobalRef(env, &jc->jFileStartCb);
	JniClearGlobalRef(env, &jc->jPageTextCb);
	JniClearGlobalRef(env, &jc->jWordFoundCb);
	JniClearGlobalRef(env, &jc->jMessageCb);
	free(jc);
}

JNIEXPORT jbyteArray JNICALL Java_VlcPdfTools_nativeGetLastError(JNIEnv *env, jclass cls, jlong handle)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;

	(void)cls;
	return JniNewCStrBytes(env, (NULL != jc) ? vlcpdf_GetLastError(jc->ctx) : "");
}

JNIEXPORT jint JNICALL Java_VlcPdfTools_nativeSetSearchWords(JNIEnv *env, jclass cls, jlong handle, jbyteArray words)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;
	char *s = JniDupBytesAsCStr(env, words);
	jint st;

	(void)cls;
	if (NULL == jc || NULL == s)
	{
		free(s);
		return (jint)VLCPDF_ERR_OUT_OF_MEMORY;
	}
	st = (jint)vlcpdf_SetSearchWords(jc->ctx, s);
	free(s);
	return st;
}

JNIEXPORT jint JNICALL Java_VlcPdfTools_nativeSetSearchSentence(JNIEnv *env, jclass cls, jlong handle, jbyteArray sent)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;
	char *s = JniDupBytesAsCStr(env, sent);
	jint st;

	(void)cls;
	if (NULL == jc || NULL == s)
	{
		free(s);
		return (jint)VLCPDF_ERR_OUT_OF_MEMORY;
	}
	st = (jint)vlcpdf_SetSearchSentence(jc->ctx, s);
	free(s);
	return st;
}

JNIEXPORT jlong JNICALL Java_VlcPdfTools_nativeGetLastMatchCount(JNIEnv *env, jclass cls, jlong handle)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;

	(void)env;
	(void)cls;
	return (NULL != jc) ? (jlong)vlcpdf_GetLastMatchCount(jc->ctx) : 0;
}

JNIEXPORT jint JNICALL Java_VlcPdfTools_nativeSetPageRange(JNIEnv *env, jclass cls, jlong handle, jint first, jint last)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;

	(void)env;
	(void)cls;
	return (NULL != jc) ? (jint)vlcpdf_SetPageRange(jc->ctx, (int32_t)first, (int32_t)last) : (jint)VLCPDF_ERR_INVALID_ARGUMENT;
}

JNIEXPORT jint JNICALL Java_VlcPdfTools_nativeSetOptionInt(JNIEnv *env, jclass cls, jlong handle, jint opt, jlong val)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;

	(void)env;
	(void)cls;
	return (NULL != jc) ? (jint)vlcpdf_SetOptionInt(jc->ctx, (vlcpdf_Option)opt, (int64_t)val) : (jint)VLCPDF_ERR_INVALID_ARGUMENT;
}

JNIEXPORT void JNICALL Java_VlcPdfTools_nativeSetFileStartCallback(JNIEnv *env, jclass cls, jlong handle, jobject cb)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;

	(void)cls;
	if (NULL == jc)
		return;
	JniClearGlobalRef(env, &jc->jFileStartCb);
	jc->mFileStart = NULL;
	if (NULL != cb)
	{
		jclass c = (*env)->GetObjectClass(env, cb);
		jc->mFileStart = (*env)->GetMethodID(env, c, "call", "([B)V");
		jc->jFileStartCb = (*env)->NewGlobalRef(env, cb);
		vlcpdf_SetFileStartCallback(jc->ctx, JniOnFileStart, jc);
	}
	else
	{
		vlcpdf_SetFileStartCallback(jc->ctx, NULL, NULL);
	}
}

JNIEXPORT void JNICALL Java_VlcPdfTools_nativeSetPageTextCallback(JNIEnv *env, jclass cls, jlong handle, jobject cb)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;

	(void)cls;
	if (NULL == jc)
		return;
	JniClearGlobalRef(env, &jc->jPageTextCb);
	jc->mPageText = NULL;
	if (NULL != cb)
	{
		jclass c = (*env)->GetObjectClass(env, cb);
		jc->mPageText = (*env)->GetMethodID(env, c, "call", "([BI[B)Z");
		jc->jPageTextCb = (*env)->NewGlobalRef(env, cb);
		vlcpdf_SetPageTextCallback(jc->ctx, JniOnPageText, jc);
	}
	else
	{
		vlcpdf_SetPageTextCallback(jc->ctx, NULL, NULL);
	}
}

JNIEXPORT void JNICALL Java_VlcPdfTools_nativeSetWordFoundCallback(JNIEnv *env, jclass cls, jlong handle, jobject cb)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;

	(void)cls;
	if (NULL == jc)
		return;
	JniClearGlobalRef(env, &jc->jWordFoundCb);
	jc->mWordFound = NULL;
	if (NULL != cb)
	{
		jclass c = (*env)->GetObjectClass(env, cb);
		jc->mWordFound = (*env)->GetMethodID(env, c, "call", "([BI[B)Z");
		jc->jWordFoundCb = (*env)->NewGlobalRef(env, cb);
		vlcpdf_SetWordFoundCallback(jc->ctx, JniOnWordFound, jc);
	}
	else
	{
		vlcpdf_SetWordFoundCallback(jc->ctx, NULL, NULL);
	}
}

JNIEXPORT void JNICALL Java_VlcPdfTools_nativeSetMessageCallback(JNIEnv *env, jclass cls, jlong handle, jobject cb)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;

	(void)cls;
	if (NULL == jc)
		return;
	JniClearGlobalRef(env, &jc->jMessageCb);
	jc->mMessage = NULL;
	if (NULL != cb)
	{
		jclass c = (*env)->GetObjectClass(env, cb);
		jc->mMessage = (*env)->GetMethodID(env, c, "call", "(I[B[B)V");
		jc->jMessageCb = (*env)->NewGlobalRef(env, cb);
		vlcpdf_SetMessageCallback(jc->ctx, JniOnMessage, jc);
	}
	else
	{
		vlcpdf_SetMessageCallback(jc->ctx, NULL, NULL);
	}
}

JNIEXPORT jint JNICALL Java_VlcPdfTools_nativeProcessFile(JNIEnv *env, jclass cls, jlong handle, jbyteArray path)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;
	char *p = JniDupBytesAsCStr(env, path);
	jint st;

	(void)cls;
	if (NULL == jc || NULL == p)
	{
		free(p);
		return (jint)VLCPDF_ERR_OUT_OF_MEMORY;
	}
	st = (jint)vlcpdf_ProcessFile(jc->ctx, p);
	free(p);
	return st;
}

JNIEXPORT jint JNICALL Java_VlcPdfTools_nativeProcessDirectory(JNIEnv *env, jclass cls, jlong handle, jbyteArray dir, jboolean rec)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;
	char *d = JniDupBytesAsCStr(env, dir);
	jint st;

	(void)cls;
	if (NULL == jc || NULL == d)
	{
		free(d);
		return (jint)VLCPDF_ERR_OUT_OF_MEMORY;
	}
	st = (jint)vlcpdf_ProcessDirectory(jc->ctx, d, rec == JNI_TRUE ? 1 : 0);
	free(d);
	return st;
}

JNIEXPORT jbyteArray JNICALL Java_VlcPdfTools_nativeGetPdfInfo(JNIEnv *env, jclass cls, jlong handle, jbyteArray path, jintArray outSt)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;
	char *p = JniDupBytesAsCStr(env, path);
	char *raw = NULL;
	jint st;
	jbyteArray res = NULL;

	(void)cls;
	if (NULL == jc || NULL == p)
	{
		free(p);
		st = (jint)VLCPDF_ERR_OUT_OF_MEMORY;
		if (NULL != outSt)
			(*env)->SetIntArrayRegion(env, outSt, 0, 1, &st);
		return NULL;
	}
	st = (jint)vlcpdf_GetPdfInfo(jc->ctx, p, &raw);
	free(p);
	if (NULL != outSt)
		(*env)->SetIntArrayRegion(env, outSt, 0, 1, &st);
	if (st == VLCPDF_OK && NULL != raw)
		res = JniNewCStrBytes(env, raw);
	vlcpdf_Free(raw);
	return res;
}

JNIEXPORT jint JNICALL Java_VlcPdfTools_nativeExtractWords(JNIEnv *env, jclass cls, jlong handle, jbyteArray path, jint order, jobject cb)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;
	char *p = JniDupBytesAsCStr(env, path);
	JniSyncCb sc;
	jint st;

	(void)cls;
	if (NULL == jc || NULL == p || NULL == cb)
	{
		free(p);
		return (jint)VLCPDF_ERR_INVALID_ARGUMENT;
	}
	sc.env = env;
	sc.cb = cb;
	sc.mid = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, cb), "call", "([B[BJ)Z");
	st = (jint)vlcpdf_ExtractWords(jc->ctx, p, (vlcpdf_WordOrder)order, JniOnExtractedWord, &sc);
	free(p);
	return st;
}

JNIEXPORT jint JNICALL Java_VlcPdfTools_nativeGetObject(JNIEnv *env, jclass cls, jlong handle, jbyteArray path, jint objNum, jboolean dec, jobject cb)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;
	char *p = JniDupBytesAsCStr(env, path);
	JniSyncCb sc;
	jint st;

	(void)cls;
	if (NULL == jc || NULL == p || NULL == cb)
	{
		free(p);
		return (jint)VLCPDF_ERR_INVALID_ARGUMENT;
	}
	sc.env = env;
	sc.cb = cb;
	sc.mid = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, cb), "call", "([BIZ[B)Z");
	st = (jint)vlcpdf_GetObject(jc->ctx, p, (int32_t)objNum, dec == JNI_TRUE ? 1 : 0, JniOnObjectData, &sc);
	free(p);
	return st;
}

JNIEXPORT jint JNICALL Java_VlcPdfTools_nativeExportQdf(JNIEnv *env, jclass cls, jlong handle, jbyteArray path, jboolean dec, jobject cb)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;
	char *p = JniDupBytesAsCStr(env, path);
	JniSyncCb sc;
	jint st;

	(void)cls;
	if (NULL == jc || NULL == p || NULL == cb)
	{
		free(p);
		return (jint)VLCPDF_ERR_INVALID_ARGUMENT;
	}
	sc.env = env;
	sc.cb = cb;
	sc.mid = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, cb), "call", "([B[B)Z");
	st = (jint)vlcpdf_ExportQdf(jc->ctx, p, dec == JNI_TRUE ? 1 : 0, JniOnQdfData, &sc);
	free(p);
	return st;
}

JNIEXPORT jint JNICALL Java_VlcPdfTools_nativeExtractImages(JNIEnv *env, jclass cls, jlong handle, jbyteArray path, jint fmt, jobject cb)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;
	char *p = JniDupBytesAsCStr(env, path);
	JniSyncCb sc;
	jint st;

	(void)cls;
	if (NULL == jc || NULL == p || NULL == cb)
	{
		free(p);
		return (jint)VLCPDF_ERR_INVALID_ARGUMENT;
	}
	sc.env = env;
	sc.cb = cb;
	sc.mid = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, cb), "call", "([BIIIIZIIIIIZDDJ[B[B[B[B)Z");
	st = (jint)vlcpdf_ExtractImages(jc->ctx, p, (vlcpdf_ImageFormat)fmt, JniOnImageData, &sc);
	free(p);
	return st;
}

JNIEXPORT jlongArray JNICALL Java_VlcPdfTools_nativeGetStats(JNIEnv *env, jclass cls, jlong handle)
{
	JniCtx *jc = (JniCtx *)(intptr_t)handle;
	int64_t p = 0, e = 0, w = 0;
	jlong buf[3];
	jlongArray arr;

	(void)cls;
	if (NULL != jc)
		vlcpdf_GetStats(jc->ctx, &p, &e, &w);
	buf[0] = (jlong)p;
	buf[1] = (jlong)e;
	buf[2] = (jlong)w;
	arr = (*env)->NewLongArray(env, 3);
	if (NULL != arr)
		(*env)->SetLongArrayRegion(env, arr, 0, 3, buf);
	return arr;
}
