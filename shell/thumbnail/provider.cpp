#include "provider.h"

#include <atomic>
#include <new>

namespace
{
std::atomic<long> live{};

class Provider final
    : public IThumbnailProvider
    , public IInitializeWithStream
{
    std::atomic<ULONG> refs{ 1 };
    IStream*           input{};

public:
    Provider ()
    {
        ++live;
    }
    ~Provider ()
    {
        if ( input )
            input->Release ();
        --live;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface ( REFIID iid, void** out ) override
    {
        if ( !out )
            return E_POINTER;
        *out = nullptr;
        if ( iid == IID_IUnknown || iid == __uuidof ( IThumbnailProvider ) )
            *out = static_cast<IThumbnailProvider*> ( this );
        else if ( iid == __uuidof ( IInitializeWithStream ) )
            *out = static_cast<IInitializeWithStream*> ( this );
        else
            return E_NOINTERFACE;
        AddRef ();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef () override
    {
        return ++refs;
    }
    ULONG STDMETHODCALLTYPE Release () override
    {
        ULONG n = --refs;
        if ( !n )
            delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE Initialize ( IStream* stream, DWORD ) override
    {
        if ( !stream )
            return E_INVALIDARG;
        if ( input )
            return HRESULT_FROM_WIN32 ( ERROR_ALREADY_INITIALIZED );
        stream->AddRef ();
        input = stream;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetThumbnail ( UINT cx, HBITMAP* bitmap, WTS_ALPHATYPE* alpha ) override
    {
        if ( !bitmap || !alpha )
            return E_POINTER;
        *bitmap = nullptr;
        *alpha  = WTSAT_UNKNOWN;
        if ( !input )
            return CO_E_NOTINITIALIZED;
        if ( !cx )
            return E_INVALIDARG;
        try
        {
            return cover ( input, cx, bitmap, alpha );
        }
        catch ( const std::bad_alloc& )
        {
            return E_OUTOFMEMORY;
        }
        catch ( ... )
        {
            return E_FAIL;
        }
    }
};

class Factory final : public IClassFactory
{
    std::atomic<ULONG> refs{ 1 };

public:
    Factory ()
    {
        ++live;
    }
    ~Factory ()
    {
        --live;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface ( REFIID iid, void** out ) override
    {
        if ( !out )
            return E_POINTER;
        *out = nullptr;
        if ( iid != IID_IUnknown && iid != IID_IClassFactory )
            return E_NOINTERFACE;
        *out = static_cast<IClassFactory*> ( this );
        AddRef ();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef () override
    {
        return ++refs;
    }
    ULONG STDMETHODCALLTYPE Release () override
    {
        ULONG n = --refs;
        if ( !n )
            delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance ( IUnknown* outer, REFIID iid, void** out ) override
    {
        if ( !out )
            return E_POINTER;
        *out = nullptr;
        if ( outer )
            return CLASS_E_NOAGGREGATION;
        auto instance = new ( std::nothrow ) Provider;
        if ( !instance )
            return E_OUTOFMEMORY;
        HRESULT hr = instance->QueryInterface ( iid, out );
        instance->Release ();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer ( BOOL lock ) override
    {
        live += lock ? 1 : -1;
        return S_OK;
    }
};
} // namespace

extern "C" __declspec ( dllexport ) HRESULT WINAPI DllGetClassObject ( REFCLSID cls, REFIID iid, void** out )
{
    if ( !out )
        return E_POINTER;
    *out = nullptr;
    if ( cls != zipId && cls != cbzId )
        return CLASS_E_CLASSNOTAVAILABLE;
    auto factory = new ( std::nothrow ) Factory;
    if ( !factory )
        return E_OUTOFMEMORY;
    HRESULT hr = factory->QueryInterface ( iid, out );
    factory->Release ();
    return hr;
}

extern "C" __declspec ( dllexport ) HRESULT WINAPI DllCanUnloadNow ()
{
    return live == 0 ? S_OK : S_FALSE;
}
