#include "gpu/ipc/service/zan/zan_gpu_api.h"

#include <cstdio>

#if __has_include("services/viz/privileged/mojom/gl/gpu_client_type.mojom-data-view.h")
#include "services/viz/privileged/mojom/gl/gpu_client_type.mojom-data-view.h"
using Client = viz::mojom::GpuClientType;
#define ZAN_TEST_REAL_ENUM 1
#else
enum class Client { kRenderer, kOOPVD, kVideoCapture, kXR, kCastMirroring, kBrowser };
#endif

int main() {
#if defined(ZAN_TEST_REAL_ENUM)
  puts("Using generated viz::mojom::GpuClientType");
#endif
  Client clients[] = {Client::kBrowser, Client::kRenderer, Client::kOOPVD,
                      Client::kVideoCapture, Client::kXR, Client::kCastMirroring};
  for (auto client : clients) {
    if (ZanAllowed(client, false) ||
        ZanAllowed(client, true) != (client == Client::kBrowser))
      return 1;
  }
  puts("GPU submission gate: disabled 0/6, enabled browser only 1/6");
}
