// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_DIAGRAM_DIAGRAM_H
#define NSX_DIAGRAM_DIAGRAM_H

#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/StructuredIR.h"

#include <string>
#include <string_view>
#include <vector>

namespace nsx::diagram {

enum class DiagramKind {
  Block,
  Fsm,
  Flow,
};

enum class DiagramFormat {
  Json,
  Svg,
  Mermaid,
};

struct DiagramProperty {
  std::string key;
  std::string value;
};

struct DiagramPort {
  std::string id;
  std::string name;
  std::string label;
  std::string portKind;    // "data" or "control"
  std::string controlKind; // "", "func_in", or "func_out"
  std::string direction;   // "input", "output", or "inout"
  std::string side;        // "WEST" or "EAST"
  double x = 0.0;
  double y = 0.0;
  unsigned bitWidth = 1;
  bool isSigned = false;
  nsx::fe::SourceLoc loc;
};

struct DiagramNode {
  std::string id;
  std::string label;
  std::string kind;
  double x = 0.0;
  double y = 0.0;
  double width = 160.0;
  double height = 52.0;
  int layer = 0;
  int order = 0;
  bool isInitial = false;
  std::vector<DiagramPort> ports;
  std::vector<DiagramProperty> properties;
  nsx::fe::SourceLoc loc;
};

struct DiagramEdge {
  std::string id;
  std::string source;
  std::string target;
  std::string sourceNode;
  std::string sourcePort;
  std::string targetNode;
  std::string targetPort;
  std::string edgeKind;    // "data", "control", "transition", or "flow"
  std::string controlKind; // "", "func_in", or "func_out"
  std::string style;       // "solid" or "dashed"
  std::string label;
  unsigned bitWidth = 0;
  nsx::fe::SourceLoc loc;
};

struct DiagramGraph {
  DiagramKind kind = DiagramKind::Block;
  std::string moduleName;
  std::string baseModuleName;
  nsx::fe::SourceLoc loc;
  double width = 480.0;
  double height = 240.0;
  std::vector<DiagramNode> nodes;
  std::vector<DiagramEdge> edges;
};

bool parseDiagramKind(std::string_view text, DiagramKind &out);
const char *diagramKindToString(DiagramKind kind);

bool parseDiagramFormat(std::string_view text, DiagramFormat &out);
const char *diagramFormatToString(DiagramFormat format);

bool resolveDiagramOutputFormat(bool hasExplicitFormat,
                                DiagramFormat explicitFormat,
                                std::string_view outputPath,
                                DiagramFormat &resolvedOut,
                                std::string &errOut,
                                std::string_view formatFlagName = "--format");

const nsx::fe::StructuredModule *
selectDiagramModule(const nsx::fe::StructuredProgram &program,
                    std::string_view topName);

DiagramGraph buildModuleDiagram(const nsx::fe::StructuredModule &mod,
                                DiagramKind kind);

bool buildProgramDiagram(const nsx::fe::StructuredProgram &program,
                         std::string_view topName, DiagramKind kind,
                         DiagramGraph &out, std::string &errOut);

std::string renderDiagramJson(const DiagramGraph &graph);
std::string renderDiagramSvg(const DiagramGraph &graph);
std::string renderDiagramMermaid(const DiagramGraph &graph);
std::string renderDiagram(const DiagramGraph &graph, DiagramFormat format);

} // namespace nsx::diagram

#endif // NSX_DIAGRAM_DIAGRAM_H
