#include "chrome/browser/ui/zan/zan_remote_backdrop_win.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <DispatcherQueue.h>
#include <combaseapi.h>
#include <d2d1effects.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <hstring.h>
#include <inspectable.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.foundation.h>
#include <windows.graphics.effects.interop.h>
#include <windows.system.h>
#include <windows.ui.composition.desktop.h>
#include <windows.ui.composition.h>
#include <windows.ui.composition.interop.h>
#include <windows.ui.viewmanagement.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <map>
#include <string_view>
#include <utility>

#include "base/win/registry.h"
#include "base/win/windows_version.h"

namespace zan {
namespace {

using Microsoft::WRL::ComPtr;
namespace comp = ABI::Windows::UI::Composition;
namespace foundation = ABI::Windows::Foundation;
namespace fx = ABI::Windows::Graphics::Effects;
namespace sys = ABI::Windows::System;

constexpr DWORD kDwmwaUseHostBackdropBrush = 17;

// Inline D2D1 effect CLSIDs (from <d2d1effects.h>) avoid <initguid.h>/dxguid.lib.
constexpr GUID kClsidD2D1GaussianBlur = {
    0x1feb6d69, 0x2fe6, 0x4ac9, {0x8c, 0x58, 0x1d, 0x7f, 0x93, 0xe7, 0xa6, 0xa5}};
constexpr GUID kClsidD2D1Saturation = {
    0x5cb2d9cf, 0x327d, 0x459f, {0xa0, 0xce, 0x40, 0xc0, 0xb2, 0x08, 0x6b, 0xf7}};

template <typename Fn>
void LoadProc(HMODULE mod, const char* name, Fn& out) {
  out = mod ? reinterpret_cast<Fn>(::GetProcAddress(mod, name)) : nullptr;
}

// Dynamic WinRT/CoreMessaging/DXGI/ntdll lookup avoids extra Chromium link libraries.
struct WinRtProcs {
  using RtlShutdownFn = BOOLEAN(NTAPI*)(void);
  decltype(&::RoInitialize) ro_init = nullptr;
  decltype(&::RoUninitialize) ro_uninit = nullptr;
  decltype(&::RoGetActivationFactory) get_activation_factory = nullptr;
  decltype(&::RoActivateInstance) activate_instance = nullptr;
  decltype(&::WindowsCreateStringReference) create_string_ref = nullptr;
  decltype(&::WindowsCreateString) create_string = nullptr;
  decltype(&::WindowsDuplicateString) duplicate_string = nullptr;
  decltype(&::WindowsDeleteString) delete_string = nullptr;
  decltype(&::CreateDispatcherQueueController) create_dispatcher_queue = nullptr;
  decltype(&::CreateDXGIFactory1) create_dxgi_factory1 = nullptr;
  RtlShutdownFn rtl_shutdown_in_progress = nullptr;
  bool loaded = false;

  bool EnsureLoaded() {
    if (loaded) return ok();
    loaded = true;
    LoadProc(::GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress", rtl_shutdown_in_progress);
    LoadProc(::LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
             "CreateDXGIFactory1", create_dxgi_factory1);
    HMODULE combase = ::LoadLibraryExW(L"combase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!combase) return false;
    LoadProc(combase, "RoInitialize", ro_init);
    LoadProc(combase, "RoUninitialize", ro_uninit);
    LoadProc(combase, "RoGetActivationFactory", get_activation_factory);
    LoadProc(combase, "RoActivateInstance", activate_instance);
    LoadProc(combase, "WindowsCreateStringReference", create_string_ref);
    LoadProc(combase, "WindowsCreateString", create_string);
    LoadProc(combase, "WindowsDuplicateString", duplicate_string);
    LoadProc(combase, "WindowsDeleteString", delete_string);
    LoadProc(::LoadLibraryExW(L"CoreMessaging.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
             "CreateDispatcherQueueController", create_dispatcher_queue);
    return ok();
  }

  bool ok() const {
    return ro_init && ro_uninit && get_activation_factory && activate_instance &&
           create_string_ref && create_string && duplicate_string && delete_string &&
           rtl_shutdown_in_progress;
  }
  bool IsShuttingDown() const noexcept {
    return rtl_shutdown_in_progress && rtl_shutdown_in_progress() != FALSE;
  }
};

WinRtProcs& Procs() {
  static WinRtProcs procs;
  return procs;
}

class HStringRef {
 public:
  template <size_t N>
  explicit HStringRef(const wchar_t (&str)[N]) {
    if (Procs().create_string_ref) {
      hr_ = Procs().create_string_ref(str, static_cast<UINT32>(N - 1), &header_, &handle_);
    }
  }
  HStringRef(const HStringRef&) = delete;
  HStringRef& operator=(const HStringRef&) = delete;
  HRESULT hr() const { return hr_; }
  HSTRING get() const { return handle_; }

 private:
  HRESULT hr_ = E_UNEXPECTED;
  HSTRING_HEADER header_ = {};
  HSTRING handle_ = nullptr;
};

template <typename T>
HRESULT GetWinRtActivationFactory(const HStringRef& class_id, ComPtr<T>& out) {
  return FAILED(class_id.hr())
             ? class_id.hr()
             : Procs().get_activation_factory(
                   class_id.get(), __uuidof(T),
                   reinterpret_cast<void**>(out.ReleaseAndGetAddressOf()));
}

HRESULT ActivateWinRtInstance(const HStringRef& class_id, ComPtr<IInspectable>& out) {
  return FAILED(class_id.hr()) ? class_id.hr()
                               : Procs().activate_instance(class_id.get(),
                                                           out.ReleaseAndGetAddressOf());
}

// Single-source D2D1 effect wrapper supporting free-threaded marshaling for
// async CompositionEffectFactory compilation on Composition worker threads.
class D2D1BackdropEffect final : public fx::IGraphicsEffect,
                                 public fx::IGraphicsEffectSource,
                                 public fx::IGraphicsEffectD2D1Interop,
                                 public IAgileObject {
 public:
  struct Prop {
    const wchar_t* name = nullptr;
    UINT index = 0;
    ComPtr<foundation::IPropertyValue> value;
  };

  D2D1BackdropEffect(GUID clsid, std::wstring_view class_name, UINT prop_count)
      : clsid_(clsid), class_name_(class_name), prop_count_(prop_count) {
    ::CoCreateFreeThreadedMarshaler(static_cast<fx::IGraphicsEffect*>(this), &ftm_);
  }
  D2D1BackdropEffect(const D2D1BackdropEffect&) = delete;
  D2D1BackdropEffect& operator=(const D2D1BackdropEffect&) = delete;

  ComPtr<fx::IGraphicsEffectSource> source;
  std::array<Prop, 3> props;

  IFACEMETHODIMP QueryInterface(REFIID riid, void** out) noexcept override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (riid == IID_IUnknown || riid == IID_IInspectable || riid == __uuidof(fx::IGraphicsEffect))
      *out = static_cast<fx::IGraphicsEffect*>(this);
    else if (riid == __uuidof(fx::IGraphicsEffectSource))
      *out = static_cast<fx::IGraphicsEffectSource*>(this);
    else if (riid == __uuidof(fx::IGraphicsEffectD2D1Interop))
      *out = static_cast<fx::IGraphicsEffectD2D1Interop*>(this);
    else if (riid == __uuidof(IAgileObject))
      *out = static_cast<IAgileObject*>(this);
    else if (riid == IID_IMarshal && ftm_)
      return ftm_->QueryInterface(riid, out);
    else
      return E_NOINTERFACE;
    AddRef();
    return S_OK;
  }
  IFACEMETHODIMP_(ULONG) AddRef() noexcept override {
    return ref_count_.fetch_add(1, std::memory_order_relaxed) + 1;
  }
  IFACEMETHODIMP_(ULONG) Release() noexcept override {
    const ULONG next = ref_count_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (next == 0) delete this;
    return next;
  }
  IFACEMETHODIMP GetIids(ULONG* count, IID** iids) noexcept override {
    if (!count || !iids) return E_POINTER;
    *count = 0; *iids = nullptr; return S_OK;
  }
  IFACEMETHODIMP GetRuntimeClassName(HSTRING* name) noexcept override {
    if (!name) return E_POINTER;
    *name = nullptr;
    return (!class_name_.empty() && Procs().create_string)
               ? Procs().create_string(
                     class_name_.data(), static_cast<UINT32>(class_name_.size()), name)
               : S_OK;
  }
  IFACEMETHODIMP GetTrustLevel(TrustLevel* level) noexcept override {
    if (!level) return E_POINTER;
    *level = BaseTrust; return S_OK;
  }
  IFACEMETHODIMP get_Name(HSTRING* out) noexcept override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (!name_) return S_OK;
    return Procs().duplicate_string ? Procs().duplicate_string(name_, out) : E_UNEXPECTED;
  }
  IFACEMETHODIMP put_Name(HSTRING value) noexcept override {
    HSTRING copy = nullptr;
    if (value) {
      if (!Procs().duplicate_string) return E_UNEXPECTED;
      const HRESULT hr = Procs().duplicate_string(value, &copy);
      if (FAILED(hr)) return hr;
    }
    if (name_ && Procs().delete_string) Procs().delete_string(name_);
    name_ = copy;
    return S_OK;
  }
  IFACEMETHODIMP GetEffectId(GUID* id) noexcept override {
    if (!id) return E_POINTER;
    *id = clsid_; return S_OK;
  }
  IFACEMETHODIMP GetNamedPropertyMapping(
      LPCWSTR key, UINT* index, fx::GRAPHICS_EFFECT_PROPERTY_MAPPING* map) noexcept override {
    if (!key || !index || !map) return E_INVALIDARG;
    for (UINT i = 0; i < prop_count_; ++i) {
      if (props[i].name && ::_wcsicmp(key, props[i].name) == 0) {
        *index = props[i].index;
        *map = fx::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
        return S_OK;
      }
    }
    return E_INVALIDARG;
  }
  IFACEMETHODIMP GetPropertyCount(UINT* count) noexcept override {
    if (!count) return E_POINTER;
    *count = prop_count_; return S_OK;
  }
  IFACEMETHODIMP GetProperty(UINT index, foundation::IPropertyValue** out) noexcept override {
    if (!out) return E_POINTER;
    for (UINT i = 0; i < prop_count_; ++i)
      if (props[i].index == index) return props[i].value.CopyTo(out);
    return E_BOUNDS;
  }
  IFACEMETHODIMP GetSourceCount(UINT* count) noexcept override {
    if (!count) return E_POINTER;
    *count = 1; return S_OK;
  }
  IFACEMETHODIMP GetSource(UINT index, fx::IGraphicsEffectSource** out) noexcept override {
    if (!out) return E_POINTER;
    return index == 0 ? source.CopyTo(out) : E_BOUNDS;
  }

 private:
  ~D2D1BackdropEffect() {
    if (name_ && Procs().delete_string && !Procs().IsShuttingDown()) Procs().delete_string(name_);
  }

  GUID clsid_;
  std::wstring_view class_name_;
  UINT prop_count_ = 0;
  std::atomic<ULONG> ref_count_{1};
  HSTRING name_ = nullptr;
  ComPtr<IUnknown> ftm_;
};

HRESULT BuildBackdropEffect(fx::IGraphicsEffectSource* source_param,
                            ComPtr<fx::IGraphicsEffect>* out_effect) {
  if (!source_param || !out_effect) return E_INVALIDARG;
  ComPtr<foundation::IPropertyValueStatics> values;
  HRESULT hr = GetWinRtActivationFactory(HStringRef(L"Windows.Foundation.PropertyValue"), values);
  if (FAILED(hr)) return hr;

  ComPtr<D2D1BackdropEffect> blur, sat;
  blur.Attach(new D2D1BackdropEffect(kClsidD2D1GaussianBlur, L"Zan.HostBackdropGaussianBlur", 3));
  blur->source = source_param;
  blur->props[0] = {L"BlurAmount", D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, nullptr};
  blur->props[1] = {L"Optimization", D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION, nullptr};
  blur->props[2] = {L"BorderMode", D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, nullptr};
  sat.Attach(new D2D1BackdropEffect(kClsidD2D1Saturation, L"Zan.HostBackdropSaturation", 1));
  sat->props[0] = {L"Saturation", D2D1_SATURATION_PROP_SATURATION, nullptr};

  ComPtr<IInspectable> v0, v1, v2, v3;
  if (FAILED(hr = values->CreateSingle(kWinRemoteBackdropBlurStdDev, &v0)) ||
      FAILED(hr = v0.As(&blur->props[0].value)) ||
      FAILED(hr = values->CreateUInt32(
          static_cast<UINT32>(D2D1_GAUSSIANBLUR_OPTIMIZATION_BALANCED), &v1)) ||
      FAILED(hr = v1.As(&blur->props[1].value)) ||
      FAILED(hr = values->CreateUInt32(static_cast<UINT32>(D2D1_BORDER_MODE_HARD), &v2)) ||
      FAILED(hr = v2.As(&blur->props[2].value)) || FAILED(hr = blur.As(&sat->source)) ||
      FAILED(hr = values->CreateSingle(kWinRemoteBackdropSaturation, &v3)) ||
      FAILED(hr = v3.As(&sat->props[0].value))) {
    return hr;
  }
  return sat.As(out_effect);
}

// HostBackdropBrush attaches yet renders opaque black on Microsoft Basic Display Adapter.
bool PrimaryDxgiAdapterIsSoftware() {
  if (!Procs().EnsureLoaded() || !Procs().create_dxgi_factory1) return true;
  ComPtr<IDXGIFactory1> factory;
  ComPtr<IDXGIAdapter1> primary;
  DXGI_ADAPTER_DESC1 desc = {};
  if (FAILED(Procs().create_dxgi_factory1(IID_PPV_ARGS(&factory))) ||
      FAILED(factory->EnumAdapters1(0, &primary)) || FAILED(primary->GetDesc1(&desc))) {
    return true;
  }
  return (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 ||
         (desc.VendorId == kWinMsBasicRenderVendorId && desc.DeviceId == kWinMsBasicRenderDeviceId);
}

bool ShouldReduceTransparencyWin(bool ro_ready) {
  base::win::RegKey key(
      HKEY_CURRENT_USER,
      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", KEY_READ);
  DWORD value = 1;
  if (key.Valid() && key.ReadValueDW(L"EnableTransparency", &value) == ERROR_SUCCESS && value == 0)
    return true;
  if (!ro_ready || !Procs().EnsureLoaded()) return true;
  ComPtr<IInspectable> settings;
  ComPtr<ABI::Windows::UI::ViewManagement::IUISettings4> effects;
  boolean enabled = FALSE;
  if (FAILED(ActivateWinRtInstance(HStringRef(L"Windows.UI.ViewManagement.UISettings"), settings)) ||
      FAILED(settings.As(&effects)) || FAILED(effects->get_AdvancedEffectsEnabled(&enabled))) {
    return true;
  }
  return !enabled;
}

// CoreMessaging binds one DispatcherQueue per thread. Keeping the thread's
// controller and WinRT init alive across manager teardown avoids the
// CoreMessaging.dll null-deref crash when ShutdownQueueAsync() is dropped
// before completion and lets a subsequent manager on the same thread reuse it.
struct ThreadDispatcherState {
  bool ro_initialized = false;
  sys::IDispatcherQueueController* controller = nullptr;
};

ThreadDispatcherState& ThreadState() {
  thread_local ThreadDispatcherState state;
  return state;
}

}  // namespace

struct ZanRemoteBackdropWin::Impl {
  struct SideVisual {
    ComPtr<comp::IVisual> visual;
    ComPtr<comp::ICompositionRoundedRectangleGeometry> geometry;
  };
  struct SurfaceEntry {
    WinRemoteBackdropSurfaceState state;
    HWND hwnd = nullptr;
    ComPtr<comp::ICompositionTarget> target;
    ComPtr<comp::IContainerVisual> root_container;
    ComPtr<comp::IVisual> root_visual;
    ComPtr<comp::IVisualCollection> children;
    std::map<int, SideVisual> side_visuals;
  };

  WinRemoteBackdropEnvCache env_cache;
  ComPtr<comp::ICompositor> compositor;
  ComPtr<comp::ICompositionEffectFactory> effect_factory;
  ComPtr<comp::ICompositionBrush> shared_brush;
  std::map<int32_t, SurfaceEntry> surfaces;

  bool EnsureWinRt() {
    if (!Procs().EnsureLoaded() || Procs().IsShuttingDown()) return false;
    auto& thread_state = ThreadState();
    if (!thread_state.ro_initialized) {
      const HRESULT hr = Procs().ro_init(RO_INIT_SINGLETHREADED);
      if (SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE) {
        thread_state.ro_initialized = true;
      } else {
        return false;
      }
    }
    return true;
  }

  const WinRemoteBackdropEnvState& GetEnvState() {
    const uint64_t now_ms = ::GetTickCount64();
    if (env_cache.IsFresh(now_ms)) return env_cache.state;
    WinRemoteBackdropEnvState env;
    env.os_supported = base::win::GetVersion() >= base::win::Version::WIN11;
    env.remote_session = ::GetSystemMetrics(SM_REMOTESESSION) != 0;
    SYSTEM_POWER_STATUS power = {};
    env.battery_saver = ::GetSystemPowerStatus(&power) != FALSE && power.SystemStatusFlag == 1;
    const bool base_ok = env.os_supported && !env.remote_session && !env.battery_saver;
    env.primary_adapter_software = base_ok ? PrimaryDxgiAdapterIsSoftware() : true;
    env.reduce_transparency =
        (base_ok && !env.primary_adapter_software) ? ShouldReduceTransparencyWin(EnsureWinRt())
                                                   : false;
    env_cache.Store(env, now_ms);
    return env_cache.state;
  }

  WinRemoteBackdropSupportInput ProbeSupportInput(HWND hwnd, bool software_renderer) {
    const bool hwnd_valid = hwnd != nullptr && ::IsWindow(hwnd) != FALSE;
    const bool no_redirection =
        hwnd_valid && (::GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP) != 0;
    if (!hwnd_valid || !no_redirection || software_renderer) {
      return {false, hwnd_valid, no_redirection, true, false, false, false};
    }
    return ComposeWinRemoteBackdropSupport(GetEnvState(), hwnd_valid, no_redirection, false);
  }

  bool EnsureCompositor() {
    if (compositor && shared_brush) {
      comp::CompositionEffectFactoryLoadStatus status =
          comp::CompositionEffectFactoryLoadStatus_Other;
      if (effect_factory && SUCCEEDED(effect_factory->get_LoadStatus(&status)) &&
          (status == comp::CompositionEffectFactoryLoadStatus_Success ||
           status == comp::CompositionEffectFactoryLoadStatus_Pending)) {
        return true;
      }
      ResetCompositorResources(false);
    }
    if (!EnsureWinRt()) return false;

    ComPtr<sys::IDispatcherQueueStatics> queues;
    ComPtr<sys::IDispatcherQueue> queue;
    if (FAILED(GetWinRtActivationFactory(HStringRef(L"Windows.System.DispatcherQueue"), queues)))
      return false;
    queues->GetForCurrentThread(&queue);
    auto& thread_state = ThreadState();
    if (!queue && !thread_state.controller) {
      if (!Procs().create_dispatcher_queue) return false;
      DispatcherQueueOptions opts = {sizeof(opts), DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE};
      PDISPATCHERQUEUECONTROLLER raw_ctrl = nullptr;
      if (FAILED(Procs().create_dispatcher_queue(opts, &raw_ctrl)) || !raw_ctrl) return false;
      thread_state.controller = reinterpret_cast<sys::IDispatcherQueueController*>(raw_ctrl);
    }

    ComPtr<IInspectable> comp_inst;
    ComPtr<comp::ICompositor3> brushes;
    ComPtr<comp::ICompositionBackdropBrush> host_backdrop;
    ComPtr<comp::ICompositionBrush> input_brush;
    ComPtr<comp::ICompositionEffectSourceParameterFactory> param_factory;
    ComPtr<comp::ICompositionEffectSourceParameter> param;
    ComPtr<fx::IGraphicsEffectSource> param_source;
    ComPtr<fx::IGraphicsEffect> effect;
    ComPtr<comp::ICompositionEffectBrush> effect_brush;
    comp::CompositionEffectFactoryLoadStatus status =
        comp::CompositionEffectFactoryLoadStatus_Other;
    HStringRef key(L"Backdrop");
    if (FAILED(ActivateWinRtInstance(HStringRef(L"Windows.UI.Composition.Compositor"), comp_inst)) ||
        FAILED(comp_inst.As(&compositor)) || FAILED(compositor.As(&brushes)) ||
        FAILED(brushes->CreateHostBackdropBrush(&host_backdrop)) ||
        FAILED(host_backdrop.As(&input_brush)) ||
        FAILED(GetWinRtActivationFactory(
            HStringRef(L"Windows.UI.Composition.CompositionEffectSourceParameter"), param_factory)) ||
        FAILED(key.hr()) || FAILED(param_factory->Create(key.get(), &param)) ||
        FAILED(param.As(&param_source)) || FAILED(BuildBackdropEffect(param_source.Get(), &effect)) ||
        FAILED(compositor->CreateEffectFactory(effect.Get(), &effect_factory)) ||
        FAILED(effect_factory->get_LoadStatus(&status)) ||
        (status != comp::CompositionEffectFactoryLoadStatus_Success &&
         status != comp::CompositionEffectFactoryLoadStatus_Pending) ||
        FAILED(effect_factory->CreateBrush(&effect_brush)) ||
        FAILED(effect_brush->SetSourceParameter(key.get(), input_brush.Get())) ||
        FAILED(effect_brush.As(&shared_brush))) {
      ResetCompositorResources(false);
      return false;
    }
    return true;
  }

  void RemoveSideVisual(SurfaceEntry& entry, int side) {
    if (auto sit = entry.side_visuals.find(side); sit != entry.side_visuals.end()) {
      if (entry.children && sit->second.visual) entry.children->Remove(sit->second.visual.Get());
      entry.side_visuals.erase(sit);
    }
  }

  void DisconnectRoot(SurfaceEntry& entry) {
    if (entry.target && entry.state.root_connected) {
      entry.target->put_Root(nullptr);
      entry.state.root_connected = false;
    }
  }

  void ClearSideVisuals(SurfaceEntry& entry) {
    if (entry.children) entry.children->RemoveAll();
    entry.side_visuals.clear();
    entry.state.ClearSides();
    DisconnectRoot(entry);
  }

  void ReleaseTarget(SurfaceEntry& entry, bool shutting_down) {
    if (shutting_down) {
      for (auto& kv : entry.side_visuals) {
        (void)kv.second.visual.Detach(); (void)kv.second.geometry.Detach();
      }
      entry.side_visuals.clear();
      (void)entry.children.Detach(); (void)entry.root_visual.Detach();
      (void)entry.root_container.Detach(); (void)entry.target.Detach();
    } else {
      if (entry.children) entry.children->RemoveAll();
      entry.side_visuals.clear();
      if (entry.target) {
        entry.target->put_Root(nullptr);
        ComPtr<foundation::IClosable> closable;
        if (SUCCEEDED(entry.target.As(&closable))) closable->Close();
      }
      entry.children.Reset(); entry.root_visual.Reset();
      entry.root_container.Reset(); entry.target.Reset();
    }
    entry.hwnd = nullptr;
    entry.state.ResetTarget();
  }

  bool EnsureTarget(SurfaceEntry& entry, HWND hwnd) {
    const uintptr_t hwnd_key = reinterpret_cast<uintptr_t>(hwnd);
    if (entry.state.NeedsTargetReleaseForHwnd(hwnd_key)) ReleaseTarget(entry, false);
    if (entry.state.target_attached && entry.target && entry.root_container &&
        entry.root_visual && entry.children) {
      return true;
    }
    if (!compositor || !shared_brush) return false;
    // Matches Invar win_app.c: opt the popup HWND into HostBackdropBrush before
    // attaching the lower target; leave the HWND attribute intact on release.
    const BOOL opt_in = TRUE;
    if (FAILED(::DwmSetWindowAttribute(hwnd, kDwmwaUseHostBackdropBrush, &opt_in, sizeof(opt_in)))) {
      return false;
    }
    ComPtr<comp::Desktop::ICompositorDesktopInterop> desktop;
    ComPtr<comp::Desktop::IDesktopWindowTarget> lower;
    if (FAILED(compositor.As(&desktop)) ||
        FAILED(desktop->CreateDesktopWindowTarget(hwnd, FALSE, &lower)) ||
        FAILED(lower.As(&entry.target)) ||
        FAILED(compositor->CreateContainerVisual(&entry.root_container)) ||
        FAILED(entry.root_container.As(&entry.root_visual)) ||
        FAILED(entry.root_container->get_Children(&entry.children)) ||
        FAILED(entry.root_visual->put_Opacity(entry.state.opacity))) {
      ReleaseTarget(entry, false);
      return false;
    }
    entry.hwnd = hwnd;
    entry.state.hwnd_key = hwnd_key;
    entry.state.target_attached = true;
    entry.state.root_connected = false;
    return true;
  }

  bool ApplySideVisual(SurfaceEntry& entry, int side, const WinRemoteBackdropRectPx& px) {
    using foundation::Numerics::Vector2;
    if (!px.valid || !compositor || !shared_brush || !entry.children) return false;
    auto it = entry.side_visuals.find(side);
    if (it == entry.side_visuals.end()) {
      ComPtr<comp::ISpriteVisual> sprite;
      ComPtr<comp::IVisual> visual;
      ComPtr<comp::ICompositor5> shapes;
      ComPtr<comp::ICompositor6> clips;
      ComPtr<comp::ICompositionRoundedRectangleGeometry> geometry;
      ComPtr<comp::ICompositionGeometry> shape;
      ComPtr<comp::ICompositionGeometricClip> geo_clip;
      ComPtr<comp::ICompositionClip> clip;
      if (FAILED(compositor->CreateSpriteVisual(&sprite)) || FAILED(sprite.As(&visual)) ||
          FAILED(compositor.As(&shapes)) || FAILED(compositor.As(&clips)) ||
          FAILED(shapes->CreateRoundedRectangleGeometry(&geometry)) ||
          FAILED(geometry.As(&shape)) ||
          FAILED(clips->CreateGeometricClipWithGeometry(shape.Get(), &geo_clip)) ||
          FAILED(geo_clip.As(&clip)) ||
          FAILED(visual->put_BorderMode(comp::CompositionBorderMode_Soft)) ||
          FAILED(visual->put_Clip(clip.Get())) || FAILED(sprite->put_Brush(shared_brush.Get()))) {
        return false;
      }
      // Keep multi-card cascade stacking deterministic in ascending `side` order.
      ComPtr<comp::IVisual> below;
      for (const auto& [existing_side, existing_sv] : entry.side_visuals)
        if (existing_side < side) below = existing_sv.visual;
      const HRESULT hr = below ? entry.children->InsertAbove(visual.Get(), below.Get())
                               : entry.children->InsertAtBottom(visual.Get());
      if (FAILED(hr)) return false;
      it = entry.side_visuals
               .emplace(side, SideVisual{std::move(visual), std::move(geometry)})
               .first;
    }
    SideVisual& sv = it->second;
    return SUCCEEDED(sv.visual->put_Size(
               Vector2{static_cast<float>(px.surface_w), static_cast<float>(px.surface_h)})) &&
           SUCCEEDED(sv.geometry->put_Offset(Vector2{px.x, px.y})) &&
           SUCCEEDED(sv.geometry->put_Size(Vector2{px.w, px.h})) &&
           SUCCEEDED(sv.geometry->put_CornerRadius(Vector2{px.radius, px.radius}));
  }

  bool RebuildSurfaceVisuals(SurfaceEntry& entry, HWND hwnd, bool* out_client_non_empty = nullptr) {
    RECT rc = {};
    const bool client_non_empty =
        ::GetClientRect(hwnd, &rc) != FALSE && rc.right > 0 && rc.bottom > 0;
    if (out_client_non_empty) *out_client_non_empty = client_non_empty;
    if (!entry.state.ShouldConnectRoot(/*supported=*/true, client_non_empty)) {
      DisconnectRoot(entry);
      return true;
    }
    bool any_applied = false;
    for (const auto& [side, rect_dip] : entry.state.sides) {
      const WinRemoteBackdropRectPx px =
          ComputeWinRemoteBackdropRectPx(rect_dip, entry.state.scale, rc.right, rc.bottom);
      if (!px.valid) {
        RemoveSideVisual(entry, side);
        continue;
      }
      if (!ApplySideVisual(entry, side, px)) return false;
      any_applied = true;
    }
    if (any_applied) {
      if (!entry.state.root_connected) {
        if (FAILED(entry.target->put_Root(entry.root_visual.Get()))) return false;
        entry.state.root_connected = true;
      }
    } else {
      DisconnectRoot(entry);
    }
    return true;
  }

  void ResetCompositorResources(bool shutting_down) {
    env_cache.Invalidate();
    for (auto& kv : surfaces) ReleaseTarget(kv.second, shutting_down);
    if (shutting_down) {
      (void)shared_brush.Detach(); (void)effect_factory.Detach(); (void)compositor.Detach();
      return;
    }
    shared_brush.Reset(); effect_factory.Reset(); compositor.Reset();
  }

  void ShutdownAll(bool shutting_down) {
    ResetCompositorResources(shutting_down);
    surfaces.clear();
  }
};

ZanRemoteBackdropWin::ZanRemoteBackdropWin() : impl_(std::make_unique<Impl>()) {}
ZanRemoteBackdropWin::~ZanRemoteBackdropWin() { Shutdown(); }

bool ZanRemoteBackdropWin::HasSurface(int32_t sid) const {
  return impl_ && impl_->surfaces.find(sid) != impl_->surfaces.end();
}

bool ZanRemoteBackdropWin::HasActiveSides(int32_t sid) const {
  if (!impl_) return false;
  auto it = impl_->surfaces.find(sid);
  return it != impl_->surfaces.end() && it->second.state.HasActiveSides();
}

void ZanRemoteBackdropWin::InvalidateSupportCache() {
  if (impl_) impl_->env_cache.Invalidate();
}

bool ZanRemoteBackdropWin::SetBackdropRect(int32_t sid, ::HWND__* hwnd, int side,
                                           const WinRemoteBackdropRectDip& rect_dip,
                                           double scale, bool software_renderer) {
  if (sid <= 0 || Procs().IsShuttingDown()) return false;
  const WinRemoteBackdropAction action = ClassifyWinRemoteBackdropRect(side, rect_dip);
  if (action == WinRemoteBackdropAction::kReject) return false;
  if (action == WinRemoteBackdropAction::kClearSide) {
    if (auto it = impl_->surfaces.find(sid); it != impl_->surfaces.end()) {
      it->second.state.sides.erase(side);
      impl_->RemoveSideVisual(it->second, side);
      if (it->second.state.ShouldDisconnectRoot()) impl_->DisconnectRoot(it->second);
    }
    return true;
  }
  if (!ShouldAllowWinRemoteBackdrop(impl_->ProbeSupportInput(hwnd, software_renderer)) ||
      !impl_->EnsureCompositor()) {
    ReleaseSurface(sid);
    return false;
  }
  auto& entry = impl_->surfaces[sid];
  entry.state.scale = (scale > 0.0 && scale <= 16.0) ? scale : 1.0;
  if (!impl_->EnsureTarget(entry, hwnd)) {
    ReleaseSurface(sid);
    return false;
  }
  entry.state.sides[side] = rect_dip;
  bool client_non_empty = false;
  if (!impl_->RebuildSurfaceVisuals(entry, hwnd, &client_non_empty)) {
    ReleaseSurface(sid);
    return false;
  }
  if (client_non_empty && entry.side_visuals.find(side) == entry.side_visuals.end()) {
    entry.state.sides.erase(side);
    return false;
  }
  return true;
}

bool ZanRemoteBackdropWin::SetBackdropOpacity(int32_t sid, double opacity) {
  if (sid <= 0 || Procs().IsShuttingDown()) return false;
  const std::optional<float> clamped = ClampWinRemoteBackdropOpacity(opacity);
  if (!clamped) return false;
  auto it = impl_->surfaces.find(sid);
  if (it == impl_->surfaces.end()) {
    if (!ShouldAllowWinRemoteBackdrop(
            ComposeWinRemoteBackdropSupport(impl_->GetEnvState(), true, true, false))) {
      return false;
    }
    it = impl_->surfaces.emplace(sid, Impl::SurfaceEntry{}).first;
  }
  it->second.state.opacity = *clamped;
  if (it->second.root_visual) it->second.root_visual->put_Opacity(*clamped);
  return true;
}

void ZanRemoteBackdropWin::SyncSurface(int32_t sid, ::HWND__* hwnd, double scale,
                                       bool software_renderer) {
  auto it = impl_->surfaces.find(sid);
  if (it == impl_->surfaces.end() || Procs().IsShuttingDown()) return;
  if (!hwnd || !::IsWindow(hwnd)) {
    ReleaseSurface(sid);
    return;
  }
  auto& entry = it->second;
  if (scale > 0.0 && scale <= 16.0) entry.state.scale = scale;
  if (entry.state.NeedsTargetReleaseForHwnd(reinterpret_cast<uintptr_t>(hwnd)))
    impl_->ReleaseTarget(entry, false);
  if (!entry.state.HasActiveSides()) return;
  if (!ShouldAllowWinRemoteBackdrop(impl_->ProbeSupportInput(hwnd, software_renderer)) ||
      !impl_->EnsureCompositor() || !impl_->EnsureTarget(entry, hwnd) ||
      !impl_->RebuildSurfaceVisuals(entry, hwnd)) {
    ReleaseSurface(sid);
  }
}

void ZanRemoteBackdropWin::ClearSurface(int32_t sid) {
  auto it = impl_->surfaces.find(sid);
  if (it == impl_->surfaces.end() || Procs().IsShuttingDown()) return;
  if (it->second.hwnd && !::IsWindow(it->second.hwnd)) {
    ReleaseSurface(sid);
    return;
  }
  impl_->ClearSideVisuals(it->second);
}

// Mid-flight release does not notify Pion; acceptable while Win11 menus keep
// `zan_menu_acrylic_tint` opaque enough (`0xE6`/`0xED`) to stay legible unbacked.
void ZanRemoteBackdropWin::ReleaseSurface(int32_t sid) {
  auto it = impl_->surfaces.find(sid);
  if (it == impl_->surfaces.end()) return;
  impl_->ReleaseTarget(it->second, Procs().IsShuttingDown());
  impl_->surfaces.erase(it);
}

void ZanRemoteBackdropWin::ReleaseAll() {
  impl_->env_cache.Invalidate();
  const bool shutting_down = Procs().IsShuttingDown();
  for (auto& kv : impl_->surfaces) impl_->ReleaseTarget(kv.second, shutting_down);
  impl_->surfaces.clear();
}

void ZanRemoteBackdropWin::Shutdown() {
  if (!impl_) return;
  impl_->ShutdownAll(Procs().IsShuttingDown());
}

}  // namespace zan
