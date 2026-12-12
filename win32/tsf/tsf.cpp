#include "tsf.h"
#include <cassert>

extern void DllAddRef();
extern void DllRelease();

namespace fcitx {
Tsf::Tsf() {
    DllAddRef();
    pipe_.setLogger(&win32::diagnostic::tsfLogger());
    candidates_.setCallbacks({
        [this](uint32_t index) { onCandidatePopupSelect(index); },
        [this](bool next) { onCandidatePopupPage(next); },
    });
    layeredCandidates_.setCallbacks({
        [this](uint32_t index) { onCandidatePopupSelect(index); },
        [this](bool next) { onCandidatePopupPage(next); },
        [this](ipc::CandidateHoverTarget target, uint32_t index) {
            onCandidatePopupHover(target, index);
        },
    });
}

Tsf::~Tsf() {
    detachRenderChannel();
    hideCandidates();
    about_.close();
    aboutUi_.reset();
    if (serviceTask_.valid()) {
        serviceTask_.wait();
    }
    DllRelease();
}

// Windows also queries ITfDisplayAttributeCollectionProvider
// {3977526D-1A0A-435A-8D06-ECC9516B484F} which is internal and we simply
// ignore.
STDAPI Tsf::QueryInterface(REFIID riid, void **ppvObject) {
    if (ppvObject == nullptr) {
        return E_INVALIDARG;
    }
    *ppvObject = nullptr;

    if (IsEqualIID(riid, IID_IUnknown) ||
        IsEqualIID(riid, IID_ITfTextInputProcessor))
        *ppvObject = (ITfTextInputProcessor *)this;
    else if (IsEqualIID(riid, IID_ITfTextInputProcessorEx))
        *ppvObject = (ITfTextInputProcessorEx *)this;
    else if (IsEqualIID(riid, IID_ITfThreadMgrEventSink))
        *ppvObject = (ITfThreadMgrEventSink *)this;
    else if (IsEqualIID(riid, IID_ITfTextEditSink))
        *ppvObject = (ITfTextEditSink *)this;
    else if (IsEqualIID(riid, IID_ITfKeyEventSink))
        *ppvObject = (ITfKeyEventSink *)this;
    else if (IsEqualIID(riid, IID_ITfCompartmentEventSink))
        *ppvObject = (ITfCompartmentEventSink *)this;
    else if (IsEqualIID(riid, IID_ITfCompositionSink))
        *ppvObject = (ITfCompositionSink *)this;
    else if (IsEqualIID(riid, IID_ITfDisplayAttributeProvider))
        *ppvObject = (ITfDisplayAttributeProvider *)this;
    else if (IsEqualIID(riid, IID_ITfTextLayoutSink))
        *ppvObject = (ITfTextLayoutSink *)this;

    if (*ppvObject) {
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

STDAPI_(ULONG) Tsf::AddRef() { return ++refCount_; }

STDAPI_(ULONG) Tsf::Release() {
    LONG ret = --refCount_;
    assert(refCount_ >= 0);
    if (refCount_ == 0) {
        delete this;
    }
    return ret;
}
} // namespace fcitx
