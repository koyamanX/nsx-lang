// SPDX-License-Identifier: Apache-2.0
#include "nsx/Diagram/Diagram.h"

#include "DiagramInternal.h"
#include "nsx/Frontend/Diagnostic.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <iomanip>
#include <ios> // IWYU pragma: keep
#include <locale>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nsx::diagram {

using nsx::fe::SourceLoc;

namespace {

// ============================================================================
// ELK-Compatible JSON Serializer (`--format json`)
// ============================================================================

void writeJsonStr(std::ostringstream &os, std::string_view text) {
  static constexpr std::array<char, 16> kHex = {
      '0', '1', '2', '3', '4', '5', '6', '7',
      '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  os.put('"');
  for (unsigned char ch : text) {
    if (ch == '"' || ch == '\\') {
      os.put('\\');
      os.put(static_cast<char>(ch));
    } else if (ch == '\n') {
      os << "\\n";
    } else if (ch == '\r') {
      os << "\\r";
    } else if (ch == '\t') {
      os << "\\t";
    } else if (ch < 0x20U) {
      os << "\\u00" << kHex[(ch >> 4U) & 0x0FU] << kHex[ch & 0x0FU];
    } else {
      os.put(static_cast<char>(ch));
    }
  }
  os.put('"');
}

void writeFixedNum(std::ostringstream &os, double val) {
  double rounded = std::round(val * 10.0) / 10.0;
  if (std::fabs(rounded - std::round(rounded)) < 1e-6) {
    os << std::llround(rounded);
  } else {
    os << std::fixed << std::setprecision(1) << rounded;
  }
}

void writeLocJson(std::ostringstream &os, const SourceLoc &loc) {
  os << "{\"file\":";
  writeJsonStr(os, loc.file);
  os << ",\"line\":" << loc.line << ",\"column\":" << loc.column << "}";
}

void writePortJson(std::ostringstream &os, const DiagramPort &p) {
  os << "{\"id\":";
  writeJsonStr(os, p.id);
  os << ",\"name\":";
  writeJsonStr(os, p.name);
  os << ",\"label\":";
  writeJsonStr(os, p.label);
  os << ",\"labels\":[{\"text\":";
  writeJsonStr(os, p.label);
  os << "}],\"port_kind\":";
  writeJsonStr(os, p.portKind);
  os << ",\"control_kind\":";
  writeJsonStr(os, p.controlKind);
  os << ",\"direction\":";
  writeJsonStr(os, p.direction);
  os << ",\"side\":";
  writeJsonStr(os, p.side);
  os << ",\"bit_width\":" << p.bitWidth
     << ",\"signed\":" << (p.isSigned ? "true" : "false") << ",\"x\":";
  writeFixedNum(os, p.x);
  os << ",\"y\":";
  writeFixedNum(os, p.y);
  os << ",\"width\":8,\"height\":8,\"properties\":{\"elk.port.side\":";
  writeJsonStr(os, p.side);
  os << "},\"loc\":";
  writeLocJson(os, p.loc);
  os << "}";
}

void writeNodeJson(std::ostringstream &os, const DiagramNode &n) {
  os << "{\"id\":";
  writeJsonStr(os, n.id);
  os << ",\"label\":";
  writeJsonStr(os, n.label);
  os << ",\"labels\":[{\"text\":";
  writeJsonStr(os, n.label);
  os << "}],\"kind\":";
  writeJsonStr(os, n.kind);
  os << ",\"is_initial\":" << (n.isInitial ? "true" : "false") << ",\"x\":";
  writeFixedNum(os, n.x);
  os << ",\"y\":";
  writeFixedNum(os, n.y);
  os << ",\"width\":";
  writeFixedNum(os, n.width);
  os << ",\"height\":";
  writeFixedNum(os, n.height);
  os << ",\"ports\":[";
  for (size_t i = 0; i < n.ports.size(); ++i) {
    if (i > 0U)
      os.put(',');
    writePortJson(os, n.ports[i]);
  }
  os << "],\"properties\":{\"elk.portConstraints\":\"FIXED_SIDE\"";
  for (const auto &prop : n.properties) {
    os.put(',');
    writeJsonStr(os, prop.key);
    os.put(':');
    writeJsonStr(os, prop.value);
  }
  os << "},\"loc\":";
  writeLocJson(os, n.loc);
  os << "}";
}

void writeNodeListJson(std::ostringstream &os,
                       const std::vector<DiagramNode> &nodes) {
  os.put('[');
  for (size_t i = 0; i < nodes.size(); ++i) {
    if (i > 0U)
      os.put(',');
    writeNodeJson(os, nodes[i]);
  }
  os.put(']');
}

void writeEdgeJson(std::ostringstream &os, const DiagramEdge &e) {
  os << "{\"id\":";
  writeJsonStr(os, e.id);
  os << ",\"sources\":[";
  writeJsonStr(os, e.source);
  os << "],\"targets\":[";
  writeJsonStr(os, e.target);
  os << "],\"source_node\":";
  writeJsonStr(os, e.sourceNode);
  os << ",\"source_port\":";
  writeJsonStr(os, e.sourcePort);
  os << ",\"target_node\":";
  writeJsonStr(os, e.targetNode);
  os << ",\"target_port\":";
  writeJsonStr(os, e.targetPort);
  os << ",\"edge_kind\":";
  writeJsonStr(os, e.edgeKind);
  os << ",\"control_kind\":";
  writeJsonStr(os, e.controlKind);
  os << ",\"style\":";
  writeJsonStr(os, e.style);
  os << ",\"label\":";
  writeJsonStr(os, e.label);
  os << ",\"labels\":[";
  if (!e.label.empty()) {
    os << "{\"text\":";
    writeJsonStr(os, e.label);
    os << "}";
  }
  os << "],\"bit_width\":" << e.bitWidth << ",\"loc\":";
  writeLocJson(os, e.loc);
  os << "}";
}

// ============================================================================
// Standalone SVG Serializer (`--format svg`)
// ============================================================================

std::string xmlEscape(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 8U);
  for (unsigned char ch : text) {
    switch (ch) {
    case '&':
      out += "&amp;";
      break;
    case '<':
      out += "&lt;";
      break;
    case '>':
      out += "&gt;";
      break;
    case '"':
      out += "&quot;";
      break;
    case '\'':
      out += "&apos;";
      break;
    default:
      if (ch >= 0x20U || ch == '\t' || ch == '\n')
        out.push_back(static_cast<char>(ch));
      break;
    }
  }
  return out;
}

void writeSvgSourceAttrs(std::ostringstream &os, const SourceLoc &loc) {
  os << " data-source-file=\"" << xmlEscape(loc.file) << "\""
     << " data-source-line=\"" << loc.line << "\""
     << " data-source-col=\"" << loc.column << "\"";
}

struct SvgAnchorPoint {
  double x = 0.0;
  double y = 0.0;
};

struct SvgAnchorTable {
  std::unordered_map<std::string, SvgAnchorPoint> portPts;
  std::unordered_map<std::string, const DiagramNode *> nodesById;
};

SvgAnchorTable buildSvgAnchorTable(const DiagramGraph &graph) {
  SvgAnchorTable tbl;
  for (const auto &n : graph.nodes) {
    tbl.nodesById[n.id] = &n;
    for (const auto &p : n.ports)
      tbl.portPts[p.id] = {n.x + p.x, n.y + p.y};
  }
  return tbl;
}

std::pair<SvgAnchorPoint, SvgAnchorPoint>
resolveEdgeEndpoints(const DiagramEdge &e, const SvgAnchorTable &tbl) {
  SvgAnchorPoint src{40.0, 60.0};
  SvgAnchorPoint dst{160.0, 60.0};

  auto spit = tbl.portPts.find(e.source);
  auto tpit = tbl.portPts.find(e.target);
  const DiagramNode *sn =
      tbl.nodesById.count(e.sourceNode) > 0U ? tbl.nodesById.at(e.sourceNode)
                                             : nullptr;
  const DiagramNode *tn =
      tbl.nodesById.count(e.targetNode) > 0U ? tbl.nodesById.at(e.targetNode)
                                             : nullptr;

  if (e.sourceNode == e.targetNode && sn != nullptr &&
      spit == tbl.portPts.end() && tpit == tbl.portPts.end()) {
    double midX = sn->x + (sn->width * 0.5);
    double dx = std::min(18.0, sn->width * 0.25);
    return {{midX - dx, sn->y}, {midX + dx, sn->y}};
  }

  if (spit != tbl.portPts.end()) {
    src = spit->second;
  } else if (sn != nullptr) {
    bool back = (tn != nullptr && tn->x < sn->x);
    src = {back ? sn->x : (sn->x + sn->width), sn->y + (sn->height * 0.5)};
  }

  if (tpit != tbl.portPts.end()) {
    dst = tpit->second;
  } else if (tn != nullptr) {
    bool back = (sn != nullptr && tn->x < sn->x);
    dst = {back ? (tn->x + tn->width) : tn->x, tn->y + (tn->height * 0.5)};
  }
  return {src, dst};
}

void writeSvgDefsAndStyles(std::ostringstream &os) {
  os << "  <defs>\n"
     << "    <style><![CDATA[\n"
     << "      .nsx-bg { fill: #ffffff; }\n"
     << "      .nsx-title { font-family: monospace, sans-serif; font-size: 14px; font-weight: bold; fill: #0f172a; }\n"
     << "      .nsx-legend-text { font-family: monospace, sans-serif; font-size: 11px; fill: #334155; }\n"
     << "      .nsx-node-shape { stroke-width: 1.6; }\n"
     << "      .nsx-node-instance .nsx-node-shape { fill: #f8fafc; stroke: #1e293b; }\n"
     << "      .nsx-node-boundary .nsx-node-shape { fill: #eff6ff; stroke: #2563eb; }\n"
     << "      .nsx-node-control .nsx-node-shape { fill: #fdf4ff; stroke: #9333ea; stroke-dasharray: 5,3; }\n"
     << "      .nsx-node-state .nsx-node-shape { fill: #f0fdf4; stroke: #15803d; }\n"
     << "      .nsx-node-flow .nsx-node-shape { fill: #fffbeb; stroke: #b45309; }\n"
     << "      .nsx-port-data { fill: #1e293b; stroke: #ffffff; stroke-width: 1; }\n"
     << "      .nsx-port-control { fill: #9333ea; stroke: #ffffff; stroke-width: 1; }\n"
     << "      .nsx-edge-data { fill: none; stroke: #1e293b; stroke-width: 1.8; }\n"
     << "      .nsx-edge-control { fill: none; stroke: #9333ea; stroke-width: 1.8; stroke-dasharray: 6,4; }\n"
     << "      .nsx-edge-transition { fill: none; stroke: #15803d; stroke-width: 1.8; }\n"
     << "      .nsx-edge-flow { fill: none; stroke: #b45309; stroke-width: 1.8; }\n"
     << "      .nsx-label { font-family: monospace, sans-serif; font-size: 12px; fill: #0f172a; }\n"
     << "      .nsx-port-label { font-family: monospace, sans-serif; font-size: 10px; fill: #334155; }\n"
     << "      .nsx-edge-label { font-family: monospace, sans-serif; font-size: 11px; fill: #1e293b; }\n"
     << "    ]]></style>\n"
     << "    <marker id=\"nsx-arrow-data\" viewBox=\"0 0 10 10\" refX=\"9\" refY=\"5\" markerWidth=\"7\" markerHeight=\"7\" orient=\"auto-start-reverse\">\n"
     << "      <path d=\"M 0 1 L 10 5 L 0 9 z\" fill=\"#1e293b\"/>\n"
     << "    </marker>\n"
     << "    <marker id=\"nsx-arrow-control\" viewBox=\"0 0 10 10\" refX=\"9\" refY=\"5\" markerWidth=\"7\" markerHeight=\"7\" orient=\"auto-start-reverse\">\n"
     << "      <polygon points=\"0,5 5,1 10,5 5,9\" fill=\"#9333ea\"/>\n"
     << "    </marker>\n"
     << "    <marker id=\"nsx-arrow-transition\" viewBox=\"0 0 10 10\" refX=\"9\" refY=\"5\" markerWidth=\"7\" markerHeight=\"7\" orient=\"auto-start-reverse\">\n"
     << "      <path d=\"M 0 1 L 10 5 L 0 9 z\" fill=\"#15803d\"/>\n"
     << "    </marker>\n"
     << "    <marker id=\"nsx-arrow-flow\" viewBox=\"0 0 10 10\" refX=\"9\" refY=\"5\" markerWidth=\"7\" markerHeight=\"7\" orient=\"auto-start-reverse\">\n"
     << "      <path d=\"M 0 1 L 10 5 L 0 9 z\" fill=\"#b45309\"/>\n"
     << "    </marker>\n"
     << "  </defs>\n";
}

std::pair<double, double>
computeSvgCanvasDimensions(const DiagramGraph &graph,
                           const SvgAnchorTable &tbl) {
  double maxW = std::max(360.0, graph.width);
  double maxH = std::max(180.0, graph.height);
  for (const auto &n : graph.nodes) {
    maxW = std::max(maxW, n.x + n.width + 20.0);
    maxH = std::max(maxH, n.y + n.height + 20.0);
  }
  for (const auto &e : graph.edges) {
    if (e.sourceNode != e.targetNode)
      continue;
    auto [src, dst] = resolveEdgeEndpoints(e, tbl);
    auto nit = tbl.nodesById.find(e.sourceNode);
    const DiagramNode *sn = (nit != tbl.nodesById.end()) ? nit->second : nullptr;
    double labelX =
        (sn != nullptr) ? (sn->x + (sn->width * 0.5)) : ((src.x + dst.x) * 0.5);
    double labelHalfW =
        e.label.empty() ? 0.0
                        : ((static_cast<double>(e.label.size()) * 3.6) + 12.0);
    double loopRight =
        std::max({src.x + 32.0, dst.x + 32.0, labelX + labelHalfW});
    maxW = std::max(maxW, loopRight + 20.0);
  }
  return {maxW, maxH};
}

void writeSvgHeaderAndLegend(std::ostringstream &os, const DiagramGraph &graph,
                             double canvasWidth) {
  os << "  <g class=\"nsx-header\">\n"
     << "    <text x=\"20\" y=\"24\" class=\"nsx-title\">"
     << xmlEscape(graph.moduleName) << " ("
     << diagramKindToString(graph.kind) << ")</text>\n";
  if (graph.kind == DiagramKind::Block) {
    double lx = std::max(220.0, canvasWidth - 280.0);
    os << "    <g class=\"nsx-legend\">\n"
       << "      <line x1=\"";
    writeFixedNum(os, lx);
    os << "\" y1=\"19\" x2=\"";
    writeFixedNum(os, lx + 26.0);
    os << "\" y2=\"19\" class=\"nsx-edge-data\" marker-end=\"url(#nsx-arrow-data)\"/>\n"
       << "      <text x=\"";
    writeFixedNum(os, lx + 32.0);
    os << "\" y=\"23\" class=\"nsx-legend-text\">data</text>\n"
       << "      <line x1=\"";
    writeFixedNum(os, lx + 82.0);
    os << "\" y1=\"19\" x2=\"";
    writeFixedNum(os, lx + 108.0);
    os << "\" y2=\"19\" class=\"nsx-edge-control\" stroke-dasharray=\"6,4\" marker-end=\"url(#nsx-arrow-control)\"/>\n"
       << "      <text x=\"";
    writeFixedNum(os, lx + 114.0);
    os << "\" y=\"23\" class=\"nsx-legend-text\">control (func_in/out)</text>\n"
       << "    </g>\n";
  }
  os << "  </g>\n";
}

const char *edgeCssClass(const DiagramEdge &e) {
  if (e.edgeKind == "control")
    return "nsx-edge-control";
  if (e.edgeKind == "transition")
    return "nsx-edge-transition";
  if (e.edgeKind == "flow")
    return "nsx-edge-flow";
  return "nsx-edge-data";
}

const char *edgeMarkerUrl(const DiagramEdge &e) {
  if (e.edgeKind == "control")
    return "url(#nsx-arrow-control)";
  if (e.edgeKind == "transition")
    return "url(#nsx-arrow-transition)";
  if (e.edgeKind == "flow")
    return "url(#nsx-arrow-flow)";
  return "url(#nsx-arrow-data)";
}

void writeSelfLoopBezier(std::ostringstream &os, const SvgAnchorPoint &src,
                         const SvgAnchorPoint &dst,
                         const DiagramNode *selfNode, double &labelXOut,
                         double &labelYOut) {
  double topBaseY =
      (selfNode != nullptr) ? selfNode->y : std::min(src.y, dst.y);
  double ctrlY = topBaseY - 38.0;
  double c1x = 0.0;
  double c2x = 0.0;
  if (src.x <= dst.x) {
    double spread = (dst.x - src.x < 8.0) ? 28.0 : 18.0;
    c1x = src.x - spread;
    c2x = dst.x + spread;
  } else {
    c1x = src.x + 28.0;
    c2x = dst.x - 28.0;
  }
  os << " C ";
  writeFixedNum(os, c1x);
  os << ' ';
  writeFixedNum(os, ctrlY);
  os << ", ";
  writeFixedNum(os, c2x);
  os << ' ';
  writeFixedNum(os, ctrlY);
  os << ", ";
  if (selfNode != nullptr)
    labelXOut = selfNode->x + (selfNode->width * 0.5);
  labelYOut = topBaseY - 34.0;
}

void writeSingleSvgEdge(std::ostringstream &os, const DiagramEdge &e,
                        const SvgAnchorTable &tbl) {
  auto [src, dst] = resolveEdgeEndpoints(e, tbl);
  os << "    <g id=\"" << xmlEscape(e.id)
     << "\" class=\"nsx-edge-group\" data-edge-kind=\""
     << xmlEscape(e.edgeKind) << "\" data-style=\"" << xmlEscape(e.style)
     << "\"";
  writeSvgSourceAttrs(os, e.loc);
  os << ">\n";

  double labelX = (src.x + dst.x) * 0.5;
  double labelY = ((src.y + dst.y) * 0.5) - 6.0;
  os << "      <path class=\"" << edgeCssClass(e) << "\"";
  if (e.style == "dashed")
    os << " stroke-dasharray=\"6,4\"";
  os << " marker-end=\"" << edgeMarkerUrl(e) << "\" d=\"M ";
  writeFixedNum(os, src.x);
  os << ' ';
  writeFixedNum(os, src.y);

  if (e.sourceNode == e.targetNode) {
    auto nit = tbl.nodesById.find(e.sourceNode);
    const DiagramNode *selfNode =
        (nit != tbl.nodesById.end()) ? nit->second : nullptr;
    writeSelfLoopBezier(os, src, dst, selfNode, labelX, labelY);
  } else if (dst.x < src.x) {
    double arcY = std::min(src.y, dst.y) - 36.0;
    os << " C ";
    writeFixedNum(os, src.x - 24.0);
    os << ' ';
    writeFixedNum(os, arcY);
    os << ", ";
    writeFixedNum(os, dst.x + 24.0);
    os << ' ';
    writeFixedNum(os, arcY);
    os << ", ";
    labelY = arcY - 4.0;
  } else {
    double bend = std::max(28.0, (dst.x - src.x) * 0.45);
    os << " C ";
    writeFixedNum(os, src.x + bend);
    os << ' ';
    writeFixedNum(os, src.y);
    os << ", ";
    writeFixedNum(os, dst.x - bend);
    os << ' ';
    writeFixedNum(os, dst.y);
    os << ", ";
  }
  writeFixedNum(os, dst.x);
  os << ' ';
  writeFixedNum(os, dst.y);
  os << "\"/>\n";

  if (!e.label.empty()) {
    os << "      <text x=\"";
    writeFixedNum(os, labelX);
    os << "\" y=\"";
    writeFixedNum(os, labelY);
    os << "\" text-anchor=\"middle\" class=\"nsx-edge-label\">"
       << xmlEscape(e.label) << "</text>\n";
  }
  os << "    </g>\n";
}

const char *nodeCategoryCssClass(const DiagramNode &n) {
  if (n.kind == "instance")
    return "nsx-node nsx-node-instance";
  if (n.kind == "boundary_control_in" || n.kind == "boundary_control_out" ||
      n.kind == "control_logic") {
    return "nsx-node nsx-node-control";
  }
  if (n.kind.rfind("boundary_", 0) == 0)
    return "nsx-node nsx-node-boundary";
  if (n.kind.rfind("fsm_", 0) == 0)
    return "nsx-node nsx-node-state";
  return "nsx-node nsx-node-flow";
}

void writeSingleSvgPort(std::ostringstream &os, const DiagramNode &n,
                        const DiagramPort &p) {
  double px = n.x + p.x;
  double py = n.y + p.y;
  os << "      <g id=\"" << xmlEscape(p.id)
     << "\" class=\"nsx-port\" data-port-kind=\"" << xmlEscape(p.portKind)
     << "\"";
  if (!p.controlKind.empty())
    os << " data-control-kind=\"" << xmlEscape(p.controlKind) << "\"";
  writeSvgSourceAttrs(os, p.loc);
  os << ">\n";

  if (p.portKind == "control") {
    os << "        <polygon class=\"nsx-port-control\" points=\"";
    writeFixedNum(os, px);
    os << ',';
    writeFixedNum(os, py - 4.5);
    os << ' ';
    writeFixedNum(os, px + 4.5);
    os << ',';
    writeFixedNum(os, py);
    os << ' ';
    writeFixedNum(os, px);
    os << ',';
    writeFixedNum(os, py + 4.5);
    os << ' ';
    writeFixedNum(os, px - 4.5);
    os << ',';
    writeFixedNum(os, py);
    os << "\"/>\n";
  } else {
    os << "        <circle class=\"nsx-port-data\" cx=\"";
    writeFixedNum(os, px);
    os << "\" cy=\"";
    writeFixedNum(os, py);
    os << "\" r=\"3.5\"/>\n";
  }

  if (n.kind == "instance") {
    bool isWest = (p.side == "WEST");
    os << "        <text x=\"";
    writeFixedNum(os, isWest ? (px + 8.0) : (px - 8.0));
    os << "\" y=\"";
    writeFixedNum(os, py + 3.5);
    os << "\" text-anchor=\"" << (isWest ? "start" : "end")
       << "\" class=\"nsx-port-label\">" << xmlEscape(p.label) << "</text>\n";
  }
  os << "      </g>\n";
}

void writeSingleSvgNode(std::ostringstream &os, const DiagramNode &n) {
  os << "    <g id=\"" << xmlEscape(n.id) << "\" class=\""
     << nodeCategoryCssClass(n) << "\" data-node-kind=\"" << xmlEscape(n.kind)
     << "\"";
  writeSvgSourceAttrs(os, n.loc);
  os << ">\n";

  if (n.kind == "fsm_initial") {
    os << "      <circle cx=\"";
    writeFixedNum(os, n.x + (n.width * 0.5));
    os << "\" cy=\"";
    writeFixedNum(os, n.y + (n.height * 0.5));
    os << "\" r=\"10\" fill=\"#15803d\"/>\n"
       << "    </g>\n";
    return;
  }

  os << "      <rect class=\"nsx-node-shape\" x=\"";
  writeFixedNum(os, n.x);
  os << "\" y=\"";
  writeFixedNum(os, n.y);
  os << "\" width=\"";
  writeFixedNum(os, n.width);
  os << "\" height=\"";
  writeFixedNum(os, n.height);
  os << "\" rx=\"8\" ry=\"8\"/>\n";

  if (n.isInitial || n.kind == "proc_finish") {
    os << "      <rect class=\"nsx-node-shape\" fill=\"none\" x=\"";
    writeFixedNum(os, n.x + 3.0);
    os << "\" y=\"";
    writeFixedNum(os, n.y + 3.0);
    os << "\" width=\"";
    writeFixedNum(os, std::max(4.0, n.width - 6.0));
    os << "\" height=\"";
    writeFixedNum(os, std::max(4.0, n.height - 6.0));
    os << "\" rx=\"6\" ry=\"6\"/>\n";
  }

  double textY = (n.kind == "instance") ? (n.y + 21.0)
                                        : (n.y + (n.height * 0.5) + 4.0);
  os << "      <text x=\"";
  writeFixedNum(os, n.x + (n.width * 0.5));
  os << "\" y=\"";
  writeFixedNum(os, textY);
  os << "\" text-anchor=\"middle\" class=\"nsx-label\">" << xmlEscape(n.label)
     << "</text>\n";

  if (n.kind == "instance" && !n.ports.empty()) {
    os << "      <line x1=\"";
    writeFixedNum(os, n.x);
    os << "\" y1=\"";
    writeFixedNum(os, n.y + 30.0);
    os << "\" x2=\"";
    writeFixedNum(os, n.x + n.width);
    os << "\" y2=\"";
    writeFixedNum(os, n.y + 30.0);
    os << "\" stroke=\"#cbd5e1\" stroke-width=\"1\"/>\n";
  }

  for (const auto &p : n.ports)
    writeSingleSvgPort(os, n, p);

  os << "    </g>\n";
}

// ============================================================================
// Mermaid Serializer (`--format mermaid`)
// ============================================================================

std::string mermaidFlowId(const std::string &rawId) {
  return "n_" + detail::sanitizeDiagramId(rawId);
}

std::string mermaidEscapeQuoted(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 8U);
  for (unsigned char ch : text) {
    if (ch == '"')
      out += "#quot;";
    else if (ch == '\n' || ch == '\r')
      out.push_back(' ');
    else if (ch >= 0x20U)
      out.push_back(static_cast<char>(ch));
  }
  return out;
}

std::string mermaidStateIdent(const DiagramNode &n) {
  bool validIdent =
      !n.label.empty() && n.label.find("__") == std::string::npos;
  for (size_t i = 0; i < n.label.size() && validIdent; ++i) {
    auto ch = static_cast<unsigned char>(n.label[i]);
    if (i == 0U)
      validIdent = (std::isalpha(ch) != 0 || ch == '_');
    else
      validIdent = (std::isalnum(ch) != 0 || ch == '_');
  }
  return validIdent ? n.label : ("s__" + detail::sanitizeDiagramId(n.id));
}

std::string renderFsmMermaid(const DiagramGraph &graph) {
  std::ostringstream os;
  os.imbue(std::locale::classic());
  os << "stateDiagram-v2\n";

  std::unordered_map<std::string, size_t> labelCounts;
  for (const auto &n : graph.nodes) {
    if (n.kind != "fsm_initial")
      ++labelCounts[n.label];
  }

  std::unordered_map<std::string, std::string> stateIdMap;
  for (const auto &n : graph.nodes) {
    if (n.kind == "fsm_initial") {
      stateIdMap[n.id] = "[*]";
      continue;
    }
    std::string chosen = (labelCounts[n.label] == 1U)
                             ? mermaidStateIdent(n)
                             : ("s__" + detail::sanitizeDiagramId(n.id));
    stateIdMap[n.id] = chosen;
    if (chosen == n.label) {
      os << "  state " << chosen << "\n";
    } else {
      os << "  state \"" << mermaidEscapeQuoted(n.label) << "\" as " << chosen
         << "\n";
    }
  }

  for (const auto &e : graph.edges) {
    auto sit = stateIdMap.find(e.sourceNode);
    auto tit = stateIdMap.find(e.targetNode);
    if (sit == stateIdMap.end() || tit == stateIdMap.end())
      continue;
    os << "  " << sit->second << " --> " << tit->second;
    if (!e.label.empty())
      os << " : " << mermaidEscapeQuoted(e.label);
    os << "\n";
  }
  return os.str();
}

std::string renderFlowchartMermaid(const DiagramGraph &graph, const char *dir) {
  std::ostringstream os;
  os.imbue(std::locale::classic());
  os << "flowchart " << dir << "\n";
  for (const auto &n : graph.nodes) {
    os << "  " << mermaidFlowId(n.id) << "[\""
       << mermaidEscapeQuoted(n.label) << "\"]\n";
  }
  for (const auto &e : graph.edges) {
    std::string src = mermaidFlowId(e.sourceNode);
    std::string dst = mermaidFlowId(e.targetNode);
    const char *arrow = (e.style == "dashed") ? "-.->" : "-->";
    os << "  " << src << ' ' << arrow;
    if (!e.label.empty())
      os << "|\"" << mermaidEscapeQuoted(e.label) << "\"|";
    os << ' ' << dst << "\n";
  }
  return os.str();
}

} // namespace

std::string renderDiagramJson(const DiagramGraph &graph) {
  std::ostringstream os;
  os.imbue(std::locale::classic());
  os << "{\"schema_version\":\"1.0\",\"id\":\"root\",\"kind\":";
  writeJsonStr(os, diagramKindToString(graph.kind));
  os << ",\"module\":";
  writeJsonStr(os, graph.moduleName);
  os << ",\"base_module\":";
  writeJsonStr(os, graph.baseModuleName);
  os << ",\"loc\":";
  writeLocJson(os, graph.loc);
  os << ",\"width\":";
  writeFixedNum(os, graph.width);
  os << ",\"height\":";
  writeFixedNum(os, graph.height);
  os << ",\"layoutOptions\":{\"elk.algorithm\":\"layered\","
        "\"elk.direction\":\"RIGHT\"},\"children\":";
  writeNodeListJson(os, graph.nodes);
  os << ",\"nodes\":";
  writeNodeListJson(os, graph.nodes);
  os << ",\"edges\":[";
  for (size_t i = 0; i < graph.edges.size(); ++i) {
    if (i > 0U)
      os.put(',');
    writeEdgeJson(os, graph.edges[i]);
  }
  os << "]}\n";
  return os.str();
}

std::string renderDiagramSvg(const DiagramGraph &graph) {
  SvgAnchorTable anchorTbl = buildSvgAnchorTable(graph);
  auto [canvasW, canvasH] = computeSvgCanvasDimensions(graph, anchorTbl);

  std::ostringstream os;
  os.imbue(std::locale::classic());
  os << "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 ";
  writeFixedNum(os, canvasW);
  os << ' ';
  writeFixedNum(os, canvasH);
  os << "\" width=\"";
  writeFixedNum(os, canvasW);
  os << "\" height=\"";
  writeFixedNum(os, canvasH);
  os << "\" data-diagram-kind=\"" << diagramKindToString(graph.kind)
     << "\" data-module=\"" << xmlEscape(graph.moduleName) << "\"";
  writeSvgSourceAttrs(os, graph.loc);
  os << ">\n";

  writeSvgDefsAndStyles(os);
  os << "  <rect class=\"nsx-bg\" x=\"0\" y=\"0\" width=\"";
  writeFixedNum(os, canvasW);
  os << "\" height=\"";
  writeFixedNum(os, canvasH);
  os << "\"/>\n";
  writeSvgHeaderAndLegend(os, graph, canvasW);

  os << "  <g class=\"nsx-edges\">\n";
  for (const auto &e : graph.edges)
    writeSingleSvgEdge(os, e, anchorTbl);
  os << "  </g>\n";

  os << "  <g class=\"nsx-nodes\">\n";
  for (const auto &n : graph.nodes)
    writeSingleSvgNode(os, n);
  os << "  </g>\n"
     << "</svg>\n";
  return os.str();
}

std::string renderDiagramMermaid(const DiagramGraph &graph) {
  if (graph.kind == DiagramKind::Fsm)
    return renderFsmMermaid(graph);
  return renderFlowchartMermaid(
      graph, (graph.kind == DiagramKind::Flow) ? "TD" : "LR");
}

std::string renderDiagram(const DiagramGraph &graph, DiagramFormat format) {
  switch (format) {
  case DiagramFormat::Json:
    return renderDiagramJson(graph);
  case DiagramFormat::Svg:
    return renderDiagramSvg(graph);
  case DiagramFormat::Mermaid:
    return renderDiagramMermaid(graph);
  }
  return renderDiagramJson(graph);
}

} // namespace nsx::diagram
