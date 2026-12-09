/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Real cv::VideoCapture, importable as cv2 for the unmodified configurator. */
#define PY_SSIZE_T_CLEAN
#include <Python.h>

#include <opencv2/videoio.hpp>
#include <string>

struct CaptureObject {
    PyObject_HEAD cv::VideoCapture *cap;
};

static void Capture_dealloc(PyObject *self_obj)
{
    CaptureObject *self = (CaptureObject *)self_obj;
    delete self->cap;
    self->cap = nullptr;
    Py_TYPE(self)->tp_free(self);
}

static int Capture_init(PyObject *self_obj, PyObject *args, PyObject *kw)
{
    CaptureObject *self = (CaptureObject *)self_obj;
    const char *path = nullptr;
    (void)kw;
    if (!PyArg_ParseTuple(args, "s", &path))
        return -1;
    delete self->cap;
    self->cap = new cv::VideoCapture(std::string(path));
    return 0;
}

static PyObject *Capture_get(PyObject *self_obj, PyObject *args)
{
    CaptureObject *self = (CaptureObject *)self_obj;
    int prop = 0;
    if (!self->cap || !PyArg_ParseTuple(args, "i", &prop))
        return NULL;
    return PyFloat_FromDouble(self->cap->get(prop));
}

static PyObject *Capture_release(PyObject *self_obj, PyObject *args)
{
    CaptureObject *self = (CaptureObject *)self_obj;
    (void)args;
    if (self->cap)
        self->cap->release();
    Py_RETURN_NONE;
}

static PyObject *Capture_isOpened(PyObject *self_obj, PyObject *args)
{
    CaptureObject *self = (CaptureObject *)self_obj;
    (void)args;
    if (self->cap && self->cap->isOpened())
        Py_RETURN_TRUE;
    Py_RETURN_FALSE;
}

static PyMethodDef Capture_methods[] = {
    {"get", Capture_get, METH_VARARGS, "VideoCapture.get"},
    {"release", Capture_release, METH_NOARGS, "VideoCapture.release"},
    {"isOpened", Capture_isOpened, METH_NOARGS, "VideoCapture.isOpened"},
    {NULL, NULL, 0, NULL},
};

static PyType_Slot Capture_slots[] = {
    {Py_tp_dealloc, (void *)Capture_dealloc},
    {Py_tp_methods, (void *)Capture_methods},
    {Py_tp_init, (void *)Capture_init},
    {Py_tp_new, (void *)PyType_GenericNew},
    {0, NULL},
};

static PyType_Spec Capture_spec = {
    "cv2.VideoCapture",
    sizeof(CaptureObject),
    0,
    Py_TPFLAGS_DEFAULT,
    Capture_slots,
};

static PyModuleDef moduledef = {
    PyModuleDef_HEAD_INIT, "cv2", "OpenCV VideoCapture wrapper", -1, NULL, NULL, NULL, NULL, NULL};

PyMODINIT_FUNC PyInit_cv2(void)
{
    PyObject *module = PyModule_Create(&moduledef);
    PyObject *type;
    if (!module)
        return NULL;
    type = PyType_FromSpec(&Capture_spec);
    if (!type) {
        Py_DECREF(module);
        return NULL;
    }
    if (PyModule_AddObject(module, "VideoCapture", type) < 0) {
        Py_DECREF(type);
        Py_DECREF(module);
        return NULL;
    }
    PyModule_AddIntConstant(module, "CAP_PROP_FRAME_WIDTH", cv::CAP_PROP_FRAME_WIDTH);
    PyModule_AddIntConstant(module, "CAP_PROP_FRAME_HEIGHT", cv::CAP_PROP_FRAME_HEIGHT);
    return module;
}
