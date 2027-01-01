// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <array>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>
#include <HLRAlgo_Projector.hxx>
#include <IMeshTools_Parameters.hxx>
#include <Message_ProgressRange.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Ax2.hxx>
#include <gp_Pnt.hxx>
#include <gp_Vec.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Wire.hxx>
#include <Mod/Part/PartGlobal.h>

class BRepFeat_MakePrism;
class BRepOffsetAPI_MakeFilling;
class BRepOffsetAPI_MakePipeShell;
class HLRBRep_Algo;
class BRepFeat_SplitShape;

/// More OCCT algorithms without element names: file readers, TechDraw tools, Python algorithm classes.
namespace Part
{
enum class FileKind
{
    Step,
    Iges,
    Brep,
    Gltf,
    Stl
};

// These run in the OCCT worker if its policy allows it. A failure is a Standard_Failure, and an
// OcctWorkerFailure if the worker itself failed.

/// Read the shapes of a file, or all of them as one shape. No value means that OCCT cannot read the
/// file. A worker failure is an OcctWorkerError, a cancelled read an AbortException.
PartExport std::optional<std::vector<TopoDS_Shape>> readFile(
    const std::string& path,
    FileKind kind,
    bool oneShape
);
/// Dump the STEP header and entity labels without transferring the geometry.
PartExport std::optional<std::string> stepSummary(const std::string& path);
/// Read a file with its names, colours and assembly structure. The result is an XCAF document in
/// the binary format of OCCT, and it is empty if OCCT cannot read the file. No value means that the
/// caller must read the file here. A failure is the same as for readFile().
struct DocumentFile
{
    std::string path;
    FileKind kind;
    /// The Resource_FormatType of a STEP file.
    int codePage = 0;
    /// Ignore the invisible entities of an IGES file.
    bool visibleOnly = true;
    /// The global setting of XCAF that gives a name to each shape without one.
    bool autoNaming = true;
};
PartExport std::optional<std::string> readDocument(const DocumentFile& file);
/// Write a shape to a STEP, IGES or STL file. The deflections are for STL. A failure of OCCT is a
/// Standard_Failure, a failure of the worker an OcctWorkerError.
enum class WriteStatus
{
    Done,
    NotTransferred,
    NotWritten
};
struct Deflection
{
    double linear = 0.0;
    double angular = 0.0;
};
PartExport WriteStatus writeFile(
    const TopoDS_Shape& shape,
    const std::string& path,
    FileKind kind,
    const Deflection& deflection = {}
);
/// Write an XCAF document in the binary format of OCCT to a STEP, IGES or glTF file. The bytes come
/// from the function. No value means that the caller must write the file here.
struct DocumentTarget
{
    std::string path;
    FileKind kind;
    /// The header of a STEP file.
    std::string author = {};
    std::string organization = {};
    std::string system = {};
    /// Write glTF as one binary file.
    bool binary = false;
};
PartExport std::optional<bool> writeDocument(
    const DocumentTarget& target,
    const std::function<std::string()>& document
);

/// One result of the check for Boolean operations: a BOPAlgo_CheckStatus and the faulty sub-shapes.
struct BooleanFault
{
    int status;
    std::vector<TopoDS_Shape> shapes;
};
struct BooleanCheck
{
    bool argumentType = true;
    bool selfIntersection = true;
    bool smallEdge = true;
    bool rebuildFace = true;
    bool continuity = true;
    bool tangent = true;
    bool mergeVertex = true;
    bool mergeEdge = true;
    bool curveOnSurface = true;
    bool parallel = true;
};
/// OCCT can change the shape, so the caller must supply a copy.
PartExport std::vector<BooleanFault> checkForBoolean(
    const TopoDS_Shape& copy,
    const BooleanCheck& options = {}
);

/// Sweeps along a wire without element names.
PartExport TopoDS_Shape pipeAlong(const TopoDS_Shape& spine, const TopoDS_Shape& profile);
PartExport TopoDS_Shape pipeShellAlong(
    const TopoDS_Shape& spine,
    const std::vector<TopoDS_Shape>& profiles,
    bool solid,
    bool frenet,
    int transition
);
/// Project shapes along the normals of the target, with 3D curves and inside its limits.
PartExport TopoDS_Shape projectOnto(const TopoDS_Shape& target, const std::vector<TopoDS_Shape>& shapes);
/// Move each of these faces of a solid by its own distance.
PartExport TopoDS_Shape
offsetFaces(const TopoDS_Shape& solid, const std::vector<std::pair<TopoDS_Shape, double>>& faces);
PartExport TopoDS_Shape offsetWire(const TopoDS_Wire& wire, double distance);
/// Build an invalid face again from its repaired wires.
PartExport TopoDS_Shape repairFace(const TopoDS_Face& face);

// The results of these share elements with their inputs. The worker only tests them first.

/// Sort the edges of a wire, connect and close it. Without sort it is only closed.
PartExport TopoDS_Wire
connectWire(const TopoDS_Wire& wire, double precision, const TopoDS_Face& face = {}, bool sort = true);
/// The same for the projected edges of CAM, with this tolerance for the vertices.
PartExport TopoDS_Wire joinWire(const TopoDS_Wire& wire, double tolerance);

/// Project the edges of each shape along the normals of a face.
PartExport std::vector<TopoDS_Shape> normalProjections(
    const TopoDS_Shape& target,
    const std::vector<TopoDS_Shape>& shapes
);
inline TopoDS_Shape normalProjection(const TopoDS_Shape& target, const TopoDS_Shape& shape)
{
    return normalProjections(target, {shape}).front();
}
/// Cut the shape by each half space on its own. A half space is the side of a plane with the point.
/// The result of a failed cut is null.
PartExport std::vector<TopoDS_Shape> cutByHalfSpaces(
    const TopoDS_Shape& shape,
    const std::vector<TopoDS_Shape>& planes,
    const std::vector<gp_Pnt>& points
);
/// Extrude a face or wire. With fill, a closed wire becomes a face first.
PartExport TopoDS_Shape extrudeTool(const TopoDS_Shape& profile, const gp_Vec& vector, bool fill = false);
PartExport TopoDS_Shape cylinderTool(const gp_Ax2& axes, double radius, double height);
/// A face from its outer wire and its holes. The result is null if the wires do not fit.
PartExport TopoDS_Shape planarFace(const std::vector<TopoDS_Shape>& wires, bool onXY = false);
/// Project faces and build clean faces from the projected wires. A face without area
/// gives null, and a face that OCCT cannot build gives an empty compound.
PartExport std::vector<TopoDS_Shape> projectFaces(
    const std::vector<TopoDS_Shape>& faces,
    const HLRAlgo_Projector& projector,
    double tolerance
);
/// Sort, orient and connect the edges of each shape, and make one wire from them.
PartExport std::vector<TopoDS_Shape> cleanWires(
    const std::vector<TopoDS_Shape>& edges,
    double precision,
    double tolerance
);

/// The same as BRepMesh_IncrementalMesh: the shape itself gets the mesh.
PartExport void meshShape(const TopoDS_Shape& shape, const IMeshTools_Parameters& parameters);
PartExport void meshShape(
    const TopoDS_Shape& shape,
    double deflection,
    bool relative = false,
    double angle = 0.5,
    bool parallel = false
);

/// The algorithms themselves. The worker compiles them too, so that both sides do the same.
namespace Occt
{
using Triple = std::array<double, 3>;
using Arg = std::variant<bool, int, double, Triple, std::string, TopoDS_Shape>;

struct Call
{
    std::string name;
    std::vector<Arg> args;

    bool operator==(const Call&) const = default;
};
using Calls = std::vector<Call>;

struct Reply
{
    std::vector<TopoDS_Shape> shapes;
    std::vector<double> numbers;
    std::vector<int> counts;
    /// A Standard_Failure with its own type.
    std::exception_ptr error = {};
    /// The gravity and the text of the OCCT messages of a file reader.
    std::vector<std::pair<int, std::string>> messages = {};
    std::string document = {};
};

/// Only the worker sets this, because Part does not use XCAF. It must call the function after the
/// start of the OCCT readers and before the read.
extern std::string (*documentReader)(const DocumentFile& file, const std::function<void()>& configure);

/// The same for the writers. The first argument has the bytes of the document.
extern bool (*documentWriter)(
    const std::string& document,
    const DocumentTarget& target,
    const std::function<void()>& configure
);

/// Run recorded calls on a new object of the named algorithm. Only document writers have a document.
Reply replay(const std::string& algorithm, const Calls& calls, const std::string& document = {});
/// The input shapes of a pipe shell for which its reply has generated shapes.
TopTools_IndexedMapOfShape pipeSources(const Calls& calls);
void applyHiddenLines(HLRBRep_Algo& algo, const Calls& calls);
void applyFeaturePrism(BRepFeat_MakePrism& maker, const Calls& calls);
void applySplit(BRepFeat_SplitShape& maker, const Calls& calls);
/// A local object with all inputs, built after the first ones of them.
std::unique_ptr<BRepOffsetAPI_MakePipeShell> rebuildPipe(const Calls& calls, std::size_t built);
std::unique_ptr<BRepOffsetAPI_MakeFilling> rebuildFilling(const Calls& calls, std::size_t built);
/// The projector axes from an origin, a Z direction and an X direction, or less of them.
gp_Ax2 projectorAxes(const std::vector<Arg>& vectors);

std::optional<std::vector<TopoDS_Shape>> readFile(const std::string& path, FileKind kind, bool oneShape);
std::vector<TopoDS_Shape> normalProjections(
    const TopoDS_Shape& target,
    const std::vector<TopoDS_Shape>& shapes
);
std::vector<TopoDS_Shape> cutByHalfSpaces(
    const TopoDS_Shape& shape,
    const std::vector<TopoDS_Shape>& planes,
    const std::vector<gp_Pnt>& points
);
TopoDS_Shape extrudeTool(const TopoDS_Shape& profile, const gp_Vec& vector, bool fill);
TopoDS_Shape cylinderTool(const gp_Ax2& axes, double radius, double height);
TopoDS_Shape planarFace(const std::vector<TopoDS_Shape>& wires, bool onXY);
std::vector<TopoDS_Shape> projectFaces(
    const std::vector<TopoDS_Shape>& faces,
    const HLRAlgo_Projector& projector,
    double tolerance
);
std::vector<TopoDS_Shape> cleanWires(
    const std::vector<TopoDS_Shape>& edges,
    double precision,
    double tolerance
);
WriteStatus writeFile(
    const TopoDS_Shape& shape,
    const std::string& path,
    FileKind kind,
    const Deflection& deflection
);
/// For each result its status, the number of its shapes and their indices in the map of all sub-shapes.
std::vector<int> checkForBoolean(const TopoDS_Shape& copy, const BooleanCheck& options);
TopoDS_Shape pipeAlong(const TopoDS_Shape& spine, const TopoDS_Shape& profile);
TopoDS_Shape pipeShellAlong(
    const TopoDS_Shape& spine,
    const std::vector<TopoDS_Shape>& profiles,
    bool solid,
    bool frenet,
    int transition,
    const Message_ProgressRange& progress = {}
);
TopoDS_Shape projectOnto(const TopoDS_Shape& target, const std::vector<TopoDS_Shape>& shapes);
TopoDS_Shape offsetFaces(
    const TopoDS_Shape& solid,
    const std::vector<std::pair<TopoDS_Shape, double>>& faces
);
TopoDS_Shape offsetWire(const TopoDS_Wire& wire, double distance);
TopoDS_Shape repairFace(const TopoDS_Face& face);
TopoDS_Wire connectWire(const TopoDS_Wire& wire, double precision, const TopoDS_Face& face, bool sort);
TopoDS_Wire joinWire(const TopoDS_Wire& wire, double tolerance);
/// The recorded form of the functions above.
Reply replayShapeTool(const Calls& calls);
/// All faces already have a mesh with these parameters.
bool isMeshed(const TopoDS_Shape& shape, const IMeshTools_Parameters& parameters);
Calls describeMesh(const TopoDS_Shape& shape, const IMeshTools_Parameters& parameters);
/// The document of the reply has the new parts of the mesh.
Reply replayMesh(const Calls& calls);
void applyMesh(const TopoDS_Shape& shape, const std::string& document);
}  // namespace Occt

/// Collects the inputs of a Python algorithm class. The Python object keeps its own OCCT object,
/// which checks each input but does not compute while the recorder is active.
class PartExport OcctRecorder
{
public:
    /// The policy decides once per object if it uses the worker.
    explicit OcctRecorder(const char* algorithm);

    bool active() const
    {
        return enabled;
    }
    void add(const char* name, std::vector<Occt::Arg> args = {});
    /// Replay the inputs in the worker, followed by this call. A model error is a Standard_Failure.
    /// No value means that the caller must compute here. With inputs, only that many calls count.
    std::optional<Occt::Reply> ask(
        const char* name,
        std::vector<Occt::Arg> args = {},
        std::optional<std::size_t> inputs = {}
    );

    /// Ask and keep the reply as the result. False means that the caller must compute here.
    /// An error keeps the last result.
    bool compute(const char* name, std::vector<Occt::Arg> args = {}, std::optional<std::size_t> inputs = {})
    {
        result = ask(name, std::move(args), inputs);
        built = inputs.value_or(calls.size());
        return result.has_value();
    }
    /// Forget all inputs and the result, for a new model in the same object.
    void clear()
    {
        calls.clear();
        replies.clear();
        result.reset();
    }

    std::optional<Occt::Reply> result;
    /// The number of inputs in the result. Later ones wait for the next computation.
    std::size_t built = 0;
    Occt::Calls calls;

private:
    /// Each query computes the whole model, so keep the replies until an input changes.
    struct Known
    {
        std::size_t inputs;
        Occt::Call call;
        Occt::Reply reply;
    };
    std::vector<Known> replies;
    std::string algorithm;
    bool enabled;
};
}  // namespace Part
