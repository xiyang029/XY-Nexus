#pragma once

#include "nr/keys.hpp"
#include "nr/feature.hpp"

namespace nexus::nr {

// Backend setters retain NGX's typed resource overloads.
template <class SetResource>
void BindEvaluateParameters(NVSDK_NGX_Parameter* parameters, const EvaluateInputs& inputs, const Controls& controls,
                            SetResource set_resource) {
  set_resource(parameters, keys::COLOR, {inputs.color, {}});
  set_resource(parameters, keys::OUTPUT, {inputs.output, {}});
  set_resource(parameters, keys::MVEC, inputs.motion);
  set_resource(parameters, keys::DEPTH, inputs.depth);
  set_resource(parameters, keys::CONTROL_MASK, inputs.control_mask);
  set_resource(parameters, keys::BACKBUFFER, inputs.backbuffer);
  set_resource(parameters, keys::UI, inputs.ui);
  set_resource(parameters, keys::UI_ALPHA, inputs.ui_alpha);
  set_resource(parameters, keys::BIDIRECTIONAL_DISTORTION_FIELD, {nullptr, {}});
  parameters->Set(keys::MVEC_SCALE_X, inputs.motion_scale_x);
  parameters->Set(keys::MVEC_SCALE_Y, inputs.motion_scale_y);
  parameters->Set(keys::INTENSITY, controls.intensity);
  parameters->Set(keys::LOCAL_TONE, controls.local_tone);
  parameters->Set(keys::LOCAL_STRUCTURE, controls.local_structure);
  parameters->Set(keys::USE_AUTO_MASK, controls.auto_mask ? 1 : 0);
  parameters->Set(keys::MASK_BLEND_MODE, controls.mask_blend_mode);
  parameters->Set(keys::SKIN_STRUCTURE, controls.skin_structure);
  parameters->Set(keys::STYLE, controls.style);
  parameters->Set(keys::RESET, inputs.reset ? 1 : 0);
  parameters->Set(keys::ENABLED, inputs.bypass ? 0 : 1);
  parameters->Set(keys::UI_CORRECTION, inputs.ui_correction ? 1 : 0);
  parameters->Set(keys::DEPTH_INVERTED, inputs.depth_inverted);
}

}  // namespace nexus::nr
