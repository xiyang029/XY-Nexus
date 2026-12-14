#pragma once

#include <string>
#include <unordered_map>
#include <variant>
#include "nr/ngx.hpp"

namespace nexus::testing {

// The suites keep their original missing-key/type-error behavior.
template<NVSDK_NGX_Result Missing = NVSDK_NGX_Result_FAIL_MissingInput,
         NVSDK_NGX_Result Mismatch = NVSDK_NGX_Result_FAIL_InvalidParameter>
struct NgxParameters : NVSDK_NGX_Parameter {
  using Value = std::variant<unsigned long long, float, double, unsigned int, int, ID3D11Resource*, ID3D12Resource*, void*>;
  std::unordered_map<std::string, Value> values;
  unsigned writes = 0u;
#define PARAMETER(Type) \
  void Set(const char* key, Type value) override { values.insert_or_assign(key, value); ++writes; } \
  NVSDK_NGX_Result Get(const char* key, Type* value) const override { \
    const auto found = values.find(key); \
    if (found == values.end()) return Missing; \
    const auto* stored = std::get_if<Type>(&found->second); \
    if (!stored) return Mismatch; \
    *value = *stored; return NVSDK_NGX_Result_Success; \
  }
  PARAMETER(unsigned long long) PARAMETER(float) PARAMETER(double) PARAMETER(unsigned int) PARAMETER(int)
  PARAMETER(ID3D11Resource*) PARAMETER(ID3D12Resource*) PARAMETER(void*)
#undef PARAMETER
  void Reset() override { values.clear(); writes = 0u; }
};

}  // namespace nexus::testing
