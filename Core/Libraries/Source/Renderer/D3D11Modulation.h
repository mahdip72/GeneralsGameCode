#ifndef RTS_D3D11_MODULATION_H
#define RTS_D3D11_MODULATION_H

namespace rts { namespace render {
class IRenderDevice;
namespace detail {

// Read-only coverage check on the direct CreateD3D11RenderDevice result.
// Call on the device owner after a successful draw.
bool D3D11ModulationBound(IRenderDevice *device);

} } }
#endif
