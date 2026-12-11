import fs from "node:fs";
import path from "node:path";

const required = [
  ["content/gpu/gpu_child_thread.cc", "ExposeInterfacesToBrowser(std::move(binders));"],
  ["content/child/child_thread_impl.cc", "ExposeChildInterfacesToBrowser(GetIOTaskRunner(),IsInBrowserProcess(),&binders);"],
  ["content/child/browser_exposed_child_interfaces.cc", "binders->Add<mojom::SyntheticTrialConfiguration>(&ChildProcessSyntheticTrialSyncer::Create,base::SequencedTaskRunner::GetCurrentDefault());"],
  ["content/child/child_process_synthetic_trial_syncer.cc", "mojo::MakeSelfOwnedReceiver(std::make_unique<ChildProcessSyntheticTrialSyncer>(),std::move(receiver));"],
  ["content/renderer/browser_exposed_renderer_interfaces.cc", "binders->Add<mojom::ResourceUsageReporter>(base::BindRepeating(&CreateResourceUsageReporter,render_thread),base::SingleThreadTaskRunner::GetCurrentDefault());"],
];

export const childProbeSources = required.map(([file]) => file);

// The protocol version control reply runs on the receiver's binding sequence.
// Check the pinned Chromium implementation whenever overlays are applied.
export function verifyChildProbeBinding(src) {
  const read = (file) => fs.readFileSync(path.join(src, file), "utf8")
    .replace(/\/\*[\s\S]*?\*\/|\/\/[^\n]*/g, "").replace(/\s+/g, "");
  for (const [file, registration] of required) {
    if (!read(file).includes(registration))
      throw new Error("Recheck Zan child probe receiver sequence and ownership in " + file);
  }
}
