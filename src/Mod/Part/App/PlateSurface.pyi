# SPDX-License-Identifier: LGPL-2.1-or-later

from Base.Metadata import export, class_declarations, forward_declarations
from BSplineSurface import BSplineSurface
from GeometrySurface import GeometrySurface

@export(
    Twin="GeomPlateSurface",
    TwinPointer="GeomPlateSurface",
    PythonName="Part.PlateSurface",
    FatherInclude="Mod/Part/App/GeometrySurfacePy.h",
    Include="Mod/Part/App/Geometry.h",
    Constructor=True,
)
@forward_declarations("""
#include <Mod/Part/App/OcctCalls.h>
""")
@class_declarations("""
public:
    // The worker cannot receive a plate surface, so makeApprox() needs its inputs.
    // shortcut: a copy of the object loses them, and then makeApprox() runs without a test.
    Occt::Calls origin;
""")
class PlateSurface(GeometrySurface):
    """
    Represents a plate surface in FreeCAD. Plate surfaces can be defined by specifying points or curves as constraints, and they can also be approximated to B-spline surfaces using the makeApprox method. This class is commonly used in CAD modeling for creating surfaces that represent flat or curved plates, such as sheet metal components or structural elements.
    """

    def makeApprox(
        self,
        *,
        Tol3d: float = 0,
        MaxSegments: int = 0,
        MaxDegree: int = 0,
        MaxDistance: float = 0,
        CritOrder: int = 0,
        Continuity: str = "",
        EnlargeCoeff: float = 0,
    ) -> BSplineSurface:
        """
        Approximate the plate surface to a B-Spline surface
        """
