#ifndef XENOLITH_CORE_XLCOREEXTERNALFRAME_H_
#define XENOLITH_CORE_XLCOREEXTERNALFRAME_H_

#include "XLCoreInfo.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::core {

// The pixel view is borrowed only while the producer is drawing the frame.
struct ExternalFrame {
	uint8_t *pixels = nullptr;
	Extent2 extent;
	URect content;
	uint32_t stride = 0;
	ImageFormat format = ImageFormat::Undefined;
	uint64_t serial = 0;
	uint32_t generation = 0;
	uint16_t slot = 0;
};

enum class ExternalFrameAction {
	Submit,
	Cancel
};
enum class ExternalFrameResult {
	Finished,
	Pending,
	Unsupported,
	Lost
};

} // namespace stappler::xenolith::core

#endif
