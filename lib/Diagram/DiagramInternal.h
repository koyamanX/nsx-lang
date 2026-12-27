// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_LIB_DIAGRAM_DIAGRAMINTERNAL_H
#define NSX_LIB_DIAGRAM_DIAGRAMINTERNAL_H

#include "nsx/Diagram/Diagram.h"
#include "nsx/Frontend/StructuredIR.h"

#include <string>
#include <string_view>

namespace nsx::diagram::detail {

std::string sanitizeDiagramId(std::string_view raw);
std::string formatPortWidthSuffix(unsigned width);
std::string formatDiagramExpr(const nsx::fe::StructuredExpr *expr);
void computeDiagramLayout(DiagramGraph &graph);

} // namespace nsx::diagram::detail

#endif // NSX_LIB_DIAGRAM_DIAGRAMINTERNAL_H
