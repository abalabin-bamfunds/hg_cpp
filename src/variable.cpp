#include <hg/type/variable.hpp>

#include <hg/type/type_map.hpp>

namespace hg {

void Variable::map_to_self(TypeMap &type_map) const { type_map.set(*this, VariableAlias{this}); }

Variable::~Variable() = default;

} // namespace hg
