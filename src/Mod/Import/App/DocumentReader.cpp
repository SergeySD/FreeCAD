// SPDX-License-Identifier: LGPL-2.1-or-later
#include "DocumentReader.h"

#include <sstream>
#include <APIHeaderSection_MakeHeader.hxx>
#include <BinXCAFDrivers_DocumentRetrievalDriver.hxx>
#include <BinXCAFDrivers_DocumentStorageDriver.hxx>
#include <DESTEP_Parameters.hxx>
#include <IGESCAFControl_Reader.hxx>
#include <IGESCAFControl_Writer.hxx>
#include <IGESControl_Controller.hxx>
#include <IGESData_GlobalSection.hxx>
#include <IGESData_IGESModel.hxx>
#include <IGESToBRep_Actor.hxx>
#include <Interface_Static.hxx>
#include <Message.hxx>
#include <PCDM_ReadWriter.hxx>
#include <RWGltf_CafReader.hxx>
#include <RWGltf_CafWriter.hxx>
#include <Resource_FormatType.hxx>
#include <STEPCAFControl_Controller.hxx>
#include <STEPCAFControl_Reader.hxx>
#include <STEPCAFControl_Writer.hxx>
#include <Standard_Failure.hxx>
#include <StepData_StepModel.hxx>
#include <Storage_Data.hxx>
#include <TCollection_HAsciiString.hxx>
#include <TColStd_IndexedDataMapOfStringString.hxx>
#include <Transfer_TransientProcess.hxx>
#include <XSControl_TransferReader.hxx>
#include <XCAFApp_Application.hxx>
#include <XSControl_WorkSession.hxx>

namespace
{
bool readStep(
    const Part::DocumentFile& file,
    const Handle(TDocStd_Document) & document,
    const Message_ProgressRange& progress
)
{
    STEPCAFControl_Reader reader;
    reader.SetColorMode(true);
    reader.SetNameMode(true);
    reader.SetLayerMode(true);
    reader.SetSHUOMode(true);
    Handle(StepData_StepModel) model = new StepData_StepModel;
    model->InternalParameters.InitFromStatic();
    model->SetSourceCodePage(static_cast<Resource_FormatType>(file.codePage));
    if (reader.ReadFile(file.path.c_str(), model->InternalParameters) != IFSelect_RetDone) {
        return false;
    }
    reader.Transfer(document, progress);
    return true;
}

bool readIges(
    const Part::DocumentFile& file,
    const Handle(TDocStd_Document) & document,
    const Message_ProgressRange& progress
)
{
    IGESCAFControl_Reader reader;
    // http://www.opencascade.org/org/forum/thread_20603/?forum=3
    reader.SetReadVisible(file.visibleOnly);
    reader.SetColorMode(true);
    reader.SetNameMode(true);
    reader.SetLayerMode(true);
    if (reader.ReadFile(file.path.c_str()) != IFSelect_RetDone) {
        return false;
    }
    reader.Transfer(document, progress);
    // http://opencascade.blogspot.de/2009/03/unnoticeable-memory-leaks-part-2.html
    Handle(IGESToBRep_Actor)::DownCast(reader.WS()->TransferReader()->Actor())
        ->SetModel(new IGESData_IGESModel);
    return true;
}

bool readGltf(
    const Part::DocumentFile& file,
    const Handle(TDocStd_Document) & document,
    const Message_ProgressRange& progress
)
{
    const double unit = 0.001;  // mm
    RWGltf_CafReader reader;
    reader.SetSystemLengthUnit(unit);
    reader.SetSystemCoordinateSystem(RWMesh_CoordinateSystem_Zup);
    reader.SetDocument(document);
    reader.SetParallel(true);
    return reader.Perform(TCollection_AsciiString(file.path.c_str()), progress);
}

bool writeStep(const Part::DocumentTarget& target, const Handle(TDocStd_Document) & document)
{
    STEPCAFControl_Writer writer;
    // Temporary workaround for OCCT 7.9+, see: https://github.com/Open-Cascade-SAS/OCCT/issues/1327
    // TODO: Remove or refine the guards or remove when the issue is fixed in OCCT 8.0.1
    writer.SetShapeFixParameters(DESTEP_Parameters::GetDefaultShapeFixParameters());
    ShapeProcess::OperationsFlags aFlags;
    aFlags.set(ShapeProcess::Operation::SplitCommonVertex);
    aFlags.set(ShapeProcess::Operation::DirectFaces);
    writer.SetShapeProcessFlags(aFlags);
    writer.Transfer(document, STEPControl_AsIs);

    // Don't set name because STEP doesn't support UTF-8
    // https://forum.freecad.org/viewtopic.php?f=8&t=52967
    const auto text = [](const std::string& value) {
        return new TCollection_HAsciiString(value.c_str());
    };
    APIHeaderSection_MakeHeader makeHeader(writer.ChangeWriter().Model());
    makeHeader.SetAuthorValue(1, text(target.author));
    makeHeader.SetOrganizationValue(1, text(target.organization));
    makeHeader.SetOriginatingSystem(text(target.system));
    makeHeader.SetDescriptionValue(1, text("FreeCAD Model"));
    const IFSelect_ReturnStatus ret = writer.Write(target.path.c_str());
    return ret != IFSelect_RetError && ret != IFSelect_RetFail && ret != IFSelect_RetStop;
}

bool writeIges(const Part::DocumentTarget& target, const Handle(TDocStd_Document) & document)
{
    const auto text = [](const char* name) {
        return new TCollection_HAsciiString(Interface_Static::CVal(name));
    };
    IGESCAFControl_Writer writer;
    IGESData_GlobalSection header = writer.Model()->GlobalSection();
    header.SetAuthorName(text("write.iges.header.author"));
    header.SetCompanyName(text("write.iges.header.company"));
    header.SetSendName(text("write.iges.header.product"));
    writer.Model()->SetGlobalSection(header);
    writer.Transfer(document);
    return writer.Write(target.path.c_str());
}

bool writeGltf(const Part::DocumentTarget& target, const Handle(TDocStd_Document) & document)
{
    TColStd_IndexedDataMapOfStringString aMetadata;
    RWGltf_CafWriter aWriter(target.path.c_str(), target.binary);
    aWriter.SetTransformationFormat(RWGltf_WriterTrsfFormat_Compact);
    // https://github.com/KhronosGroup/glTF/blob/master/specification/2.0/README.md#coordinate-system-and-units
    aWriter.ChangeCoordinateSystemConverter().SetInputLengthUnit(0.001);  // NOLINT
    aWriter.ChangeCoordinateSystemConverter().SetInputCoordinateSystem(RWMesh_CoordinateSystem_Zup);
    aWriter.SetParallel(true);
    return aWriter.Perform(document, aMetadata, Message_ProgressRange());
}
}  // namespace

bool Import::readFile(
    const Part::DocumentFile& file,
    const Handle(TDocStd_Document) & document,
    const Message_ProgressRange& progress,
    const std::function<void()>& configure
)
{
    IGESControl_Controller::Init();
    STEPCAFControl_Controller::Init();
    if (configure) {
        configure();
    }
    switch (file.kind) {
        case Part::FileKind::Step:
            return readStep(file, document, progress);
        case Part::FileKind::Iges:
            return readIges(file, document, progress);
        case Part::FileKind::Gltf:
            return readGltf(file, document, progress);
        default:
            return false;
    }
}

bool Import::writeFile(
    const Part::DocumentTarget& target,
    const Handle(TDocStd_Document) & document,
    const std::function<void()>& configure
)
{
    IGESControl_Controller::Init();
    STEPCAFControl_Controller::Init();
    if (configure) {
        configure();
    }
    switch (target.kind) {
        case Part::FileKind::Step:
            return writeStep(target, document);
        case Part::FileKind::Iges:
            return writeIges(target, document);
        case Part::FileKind::Gltf:
            return writeGltf(target, document);
        default:
            return false;
    }
}

std::string Import::storeDocument(const Handle(TDocStd_Document) & document, bool meshes)
{
    // The format needs a stream with positions, so the callers check the size afterwards.
    std::ostringstream out;
    const Handle(BinXCAFDrivers_DocumentStorageDriver) driver = new BinXCAFDrivers_DocumentStorageDriver;
    if (meshes) {
        driver->SetWithTriangles(Message::DefaultMessenger(), true);
        driver->SetWithNormals(Message::DefaultMessenger(), true);
    }
    driver->Write(document, out);
    if (!out || driver->IsError()) {
        throw Standard_Failure("Cannot store the document of the file");
    }
    return std::move(out).str();
}

bool Import::loadDocument(
    const std::string& bytes,
    const Handle(TDocStd_Document) & document,
    const Message_ProgressRange& progress
)
{
    std::istringstream in(bytes);
    // The driver expects the stream behind the header.
    Handle(Storage_Data) header;
    PCDM_ReadWriter::FileFormat(in, header);
    const Handle(BinXCAFDrivers_DocumentRetrievalDriver) driver
        = new BinXCAFDrivers_DocumentRetrievalDriver;
    driver->Read(in, header, document, XCAFApp_Application::GetApplication(), {}, progress);
    return driver->GetStatus() == PCDM_RS_OK;
}
