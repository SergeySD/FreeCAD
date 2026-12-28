// SPDX-License-Identifier: LGPL-2.1-or-later
#include "DocumentReader.h"

#include <IGESCAFControl_Reader.hxx>
#include <IGESControl_Controller.hxx>
#include <IGESData_GlobalSection.hxx>
#include <IGESData_IGESModel.hxx>
#include <IGESToBRep_Actor.hxx>
#include <RWGltf_CafReader.hxx>
#include <Resource_FormatType.hxx>
#include <STEPCAFControl_Controller.hxx>
#include <STEPCAFControl_Reader.hxx>
#include <StepData_StepModel.hxx>
#include <Transfer_TransientProcess.hxx>
#include <XSControl_TransferReader.hxx>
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
