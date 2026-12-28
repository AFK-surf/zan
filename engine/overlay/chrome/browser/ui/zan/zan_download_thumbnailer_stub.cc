#include "chrome/browser/ui/zan/zan_download_thumbnail_platform.h"

#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/task/sequenced_task_runner.h"

namespace zan {

void GenerateDownloadThumbnailAsync(
    const base::FilePath& path,
    int pixel_size,
    base::OnceCallback<void(std::vector<uint8_t>)> callback) {
  (void)path;
  (void)pixel_size;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(std::move(callback), std::vector<uint8_t>()));
}

}  // namespace zan
