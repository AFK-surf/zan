import fs from "node:fs";
import path from "node:path";

const required = [
  ["content/gpu/gpu_child_thread.cc", "ExposeInterfacesToBrowser(std::move(binders));"],
  ["content/child/child_thread_impl.cc", "ExposeChildInterfacesToBrowser(GetIOTaskRunner(),IsInBrowserProcess(),&binders);"],
  ["content/child/browser_exposed_child_interfaces.cc", "binders->Add<mojom::SyntheticTrialConfiguration>(&ChildProcessSyntheticTrialSyncer::Create,base::SequencedTaskRunner::GetCurrentDefault());"],
  ["content/child/child_process_synthetic_trial_syncer.cc", "mojo::MakeSelfOwnedReceiver(std::make_unique<ChildProcessSyntheticTrialSyncer>(),std::move(receiver));"],
  ["content/renderer/browser_exposed_renderer_interfaces.cc", "binders->Add<mojom::ResourceUsageReporter>(base::BindRepeating(&CreateResourceUsageReporter,render_thread),base::SingleThreadTaskRunner::GetCurrentDefault());"],
  // BindZanMediaMetricsProvider in content/browser/browser_interface_binders.cc mirrors
  // RenderFrameHostImpl::BindMediaMetricsProviderReceiver + CreateAutoPipReasonCallback
  // so render_frame_host_impl.cc stays unpatched. Pin both upstream bodies verbatim so
  // any Chromium roll drift fails cold-check / apply immediately.
  [
    "content/browser/renderer_host/render_frame_host_impl.cc",
    "voidRenderFrameHostImpl::BindMediaMetricsProviderReceiver(mojo::PendingReceiver<media::mojom::MediaMetricsProvider>receiver){media::VideoDecodePerfHistory::SaveCallbacksave_stats_cb;if(GetSiteInstance()->GetBrowserContext()->GetVideoDecodePerfHistory()){save_stats_cb=GetSiteInstance()->GetBrowserContext()->GetVideoDecodePerfHistory()->GetSaveCallback();}autois_shutting_down_cb=base::BindRepeating([](base::WeakPtr<RenderFrameHostImpl>rfh){if(GetContentClient()->browser()->IsShuttingDown()){returntrue;}return!rfh||rfh->GetLifecycleState()==LifecycleState::kPendingDeletion;},weak_ptr_factory_.GetWeakPtr());media::MediaMetricsProvider::Create(GetUserBrowserContext(*this)->IsOffTheRecord()?media::MediaMetricsProvider::BrowsingMode::kIncognito:media::MediaMetricsProvider::BrowsingMode::kNormal,IsOutermostMainFrame()?media::MediaMetricsProvider::FrameStatus::kTopFrame:media::MediaMetricsProvider::FrameStatus::kNotTopFrame,GetPage().last_main_document_source_id(),std::move(save_stats_cb),std::move(is_shutting_down_cb),CreateAutoPipReasonCallback(),std::move(receiver));}",
    "Recheck Zan BindZanMediaMetricsProvider parity against upstream in ",
  ],
  [
    "content/browser/renderer_host/render_frame_host_impl.cc",
    "media::PictureInPictureEventsInfo::AutoPipReasonCallbackRenderFrameHostImpl::CreateAutoPipReasonCallback(){returnbase::BindRepeating([](base::WeakPtr<RenderFrameHostImpl>rfh){if(rfh==nullptr){returnmedia::PictureInPictureEventsInfo::AutoPipReason::kUnknown;}returnrfh->delegate()->GetAutoPipInfo().auto_pip_reason;},weak_ptr_factory_.GetWeakPtr());}",
    "Recheck Zan BindZanMediaMetricsProvider parity against upstream in ",
  ],
];

export const childProbeSources = [...new Set(required.map(([file]) => file))];

// The protocol version control reply runs on the receiver's binding sequence,
// and BindZanMediaMetricsProvider mirrors RenderFrameHostImpl's MediaMetricsProvider binder.
// Check the pinned Chromium implementation whenever overlays are applied.
export function verifyChildProbeBinding(src) {
  const read = (file) => fs.readFileSync(path.join(src, file), "utf8")
    .replace(/\/\*[\s\S]*?\*\/|\/\/[^\n]*/g, "").replace(/\s+/g, "");
  for (const [file, registration, message] of required) {
    if (!read(file).includes(registration))
      throw new Error((message ?? "Recheck Zan child probe receiver sequence and ownership in ") + file);
  }
}
