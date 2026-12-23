"""Writes the skel_normals fixtures (standard library only): tubes with authored normals on a skeleton, and
the same tubes without one. Those are posed here, by linear blend skinning with the inverse transpose for
the normals, so the two files of a pair render alike.

Run from this directory: python make_skel_normals.py
"""

import math

SIDES = 8
RINGS = 5
BEND = 80  # degrees that the second joint turns


# Row vectors and matrices of rows, as in USD.
def multiply(*matrices):
    result = matrices[0]
    for m in matrices[1:]:
        result = [[sum(row[k] * m[k][j] for k in range(4)) for j in range(4)] for row in result]
    return result


def translate(x, y, z):
    return [[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0], [x, y, z, 1]]


def scale(x, y, z):
    return [[x, 0, 0, 0], [0, y, 0, 0], [0, 0, z, 0], [0, 0, 0, 1]]


def rotate_z(degrees):
    c, s = math.cos(math.radians(degrees)), math.sin(math.radians(degrees))
    return [[c, s, 0, 0], [-s, c, 0, 0], [0, 0, 1, 0], [0, 0, 0, 1]]


def cross(a, b):
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]


def unit(v):
    length = math.sqrt(sum(x * x for x in v))
    return [x / length for x in v]


def move_point(p, m):
    return [sum(p[i] * m[i][j] for i in range(3)) + m[3][j] for j in range(3)]


def move_normal(n, m):
    # The cofactors are the inverse transpose times the determinant, which is positive here.
    a, b, c = m[0][:3], m[1][:3], m[2][:3]
    cofactors = cross(b, c), cross(c, a), cross(a, b)
    return unit([sum(n[i] * cofactors[i][j] for i in range(3)) for j in range(3)])


# The tube in the bind pose, along y from -1 to 1 and narrower at the top. The second joint is at the
# origin and takes over from the first one between y -0.5 and 0.5.
POINTS, NORMALS, WEIGHTS, INDICES = [], [], [], []
for ring in range(RINGS):
    y = 2 * ring / (RINGS - 1) - 1
    for side in range(SIDES):
        c, s = math.cos(2 * math.pi * side / SIDES), math.sin(2 * math.pi * side / SIDES)
        radius = 0.35 - 0.15 * y
        POINTS.append([radius * c, y, radius * s])
        NORMALS.append(unit([c, 0.15, s]))
        WEIGHTS.append(min(max(0.5 + y, 0), 1))
        if ring + 1 < RINGS:
            INDICES += [SIDES * r + k % SIDES
                        for r, k in ((ring, side), (ring + 1, side), (ring + 1, side + 1), (ring, side + 1))]
FACES = [INDICES[i:i + 4] for i in range(0, len(INDICES), 4)]
FACE_NORMALS = [unit([sum(NORMALS[i][j] for i in face) for j in range(3)]) for face in FACES]

# The mesh is modelled lying and at half the length; geomBindTransform brings it to the bind pose.
GEOM_BIND = multiply(scale(2, 1, 1), rotate_z(90), translate(0, 0.5, 0))
TO_MODEL = multiply(translate(0, -0.5, 0), rotate_z(-90), scale(0.5, 1, 1))
RIG_SCALE = (0.8, 1.1, 0.8)


def number(x):
    return "0" if abs(x) < 5e-8 else f"{x:.7g}"


def array(values):
    return "[" + ", ".join(f"({', '.join(map(number, v))})" if isinstance(v, list) else number(v) for v in values) + "]"


def matrix(m):
    return "(" + ", ".join(f"({', '.join(map(number, row))})" for row in m) + ")"


def primvar(kind, name, values, interpolation, element_size=None):
    size = f"            elementSize = {element_size}\n" if element_size else ""
    return f'        {kind}[] {name} = {array(values)} (\n{size}            interpolation = "{interpolation}"\n        )\n'


def tube(points, properties, skinned):
    schemas = ' (\n        prepend apiSchemas = ["SkelBindingAPI"]\n    )' if skinned else ""
    return f'''
    def Mesh "Tube"{schemas}
    {{
        point3f[] points = {array(points)}
        int[] faceVertexCounts = {[4] * len(FACES)}
        int[] faceVertexIndices = {INDICES}
        uniform token subdivisionScheme = "none"
        color3f[] primvars:displayColor = [(0.7, 0.6, 0.5)]
{properties}    }}
'''


def placed(x, y):
    return (f"    double3 xformOp:translate = ({x}, {y}, 0)\n    float3 xformOp:scale = {RIG_SCALE}\n"
            '    uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:scale"]\n')


def binding(rigid):
    if rigid:
        influences = (primvar("int", "primvars:skel:jointIndices", [1], "constant", 1) +
                      primvar("float", "primvars:skel:jointWeights", [1], "constant", 1))
    else:
        weights = [w for tip in WEIGHTS for w in (1 - tip, tip)]
        influences = (primvar("int", "primvars:skel:jointIndices", [0, 1] * len(POINTS), "vertex", 2) +
                      primvar("float", "primvars:skel:jointWeights", weights, "vertex", 2))
    return influences + f"        matrix4d primvars:skel:geomBindTransform = {matrix(GEOM_BIND)}\n"


def skinned_tube(name, x, y, normals, rigid=False, kind="def"):
    points = [move_point(p, TO_MODEL) for p in POINTS]
    return (f'\n{kind} SkelRoot "{name}" (\n    prepend inherits = </Rig>\n)\n{{\n{placed(x, y)}' +
            tube(points, normals([move_normal(n, TO_MODEL) for n in NORMALS],
                                 [move_normal(n, TO_MODEL) for n in FACE_NORMALS]) + binding(rigid), True) + "}\n")


def posed_tube(name, x, y, normals, rigid=False):
    turn = rotate_z(BEND)
    weights = [1] * len(POINTS) if rigid else WEIGHTS

    def skin(vectors, weights, move):
        return [[(1 - w) * a + w * b for a, b in zip(v, move(v, turn))] for v, w in zip(vectors, weights)]

    return (f'\ndef Xform "{name}"\n{{\n{placed(x, y)}' +
            tube(skin(POINTS, weights, move_point),
                 normals([unit(n) for n in skin(NORMALS, weights, move_normal)],
                         [move_normal(n, turn) for n in FACE_NORMALS]), False) + "}\n")


def vertex(normals, face_normals):
    return primvar("normal3f", "normals", normals, "vertex")


def face_varying(normals, face_normals):
    return primvar("normal3f", "normals", [normals[i] for i in INDICES], "faceVarying")


def uniform(normals, face_normals):
    return primvar("normal3f", "normals", face_normals, "uniform")


def indexed(normals, face_normals):
    order = list(range(len(FACES)))[::-1]
    return (primvar("normal3f", "primvars:normals", face_normals[::-1], "uniform") +
            f"        int[] primvars:normals:indices = {order}\n")


def constant(normals, face_normals):
    return primvar("normal3f", "normals", normals[:1], "constant")


def none(normals, face_normals):
    return ""


def quaternion(degrees):
    return f"({number(math.cos(math.radians(degrees / 2)))}, 0, 0, {number(math.sin(math.radians(degrees / 2)))})"


def rig(rotations):
    return f'''
class SkelRoot "Rig" (
    prepend apiSchemas = ["SkelBindingAPI"]
)
{{
    rel skel:skeleton = <Skeleton>
    rel skel:animationSource = <Animation>

    def Skeleton "Skeleton"
    {{
        uniform token[] joints = ["Root", "Root/Tip"]
        uniform matrix4d[] bindTransforms = [{matrix(translate(0, -1, 0))}, {matrix(translate(0, 0, 0))}]
        uniform matrix4d[] restTransforms = [{matrix(translate(0, -1, 0))}, {matrix(translate(0, 1, 0))}]
    }}

    def SkelAnimation "Animation"
    {{
        uniform token[] joints = ["Root", "Root/Tip"]
        float3[] translations = [(0, -1, 0), (0, 1, 0)]
        quatf[] rotations{rotations}
        half3[] scales = [(1, 1, 1), (1, 1, 1)]
    }}
}}
'''


BENT = rig(f" = [(1, 0, 0, 0), {quaternion(BEND)}]")


def write(name, comment, content, shutter=""):
    text = f'''#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
    metersPerUnit = 1
    startTimeCode = 0
    endTimeCode = 2
    timeCodesPerSecond = 24
)

{comment}
# Written by make_skel_normals.py.
{content}
def Xform "World"
{{
    def Camera "Camera"
    {{
        float focalLength = 35
        float horizontalAperture = 20
        float verticalAperture = 20
        float2 clippingRange = (0.1, 100)
{shutter}        double3 xformOp:translate = (0, 0, 9)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }}

    def DomeLight "Dome"
    {{
        float inputs:intensity = 0.3
    }}

    def DistantLight "Sun"
    {{
        float inputs:intensity = 2.5
        float inputs:angle = 2
        float3 xformOp:rotateXYZ = (-50, 30, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
    }}
}}
'''
    with open(name, "w", encoding="utf-8") as f:
        f.write(text)


INSTANCE = '''
def Xform "Instance" (
    instanceable = true
    prepend references = </Prototype>
)
{
    double3 xformOp:translate = (1.1, -1.2, 0)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}
'''


def prototype():
    lines = skinned_tube("Vertex", 0, 0, vertex).split("\n")
    return ('\nclass Xform "Prototype"\n{' + "\n".join("    " + line if line else line for line in lines) + "}\n")


write("skel_normals.usda",
      "# UsdSkel skinning of authored normals: tubes whose second joint bends them, with a normal per\n"
      "# point or per face corner, a rigid binding, and a native instance of a rig.\n"
      "# skel_normals_posed.usda has the same tubes without a skeleton.",
      BENT + skinned_tube("Vertex", -1.1, 1.2, vertex) + skinned_tube("FaceVarying", 1.1, 1.2, face_varying) +
      skinned_tube("Rigid", -1.1, -1.2, vertex, rigid=True) + prototype() + INSTANCE)
write("skel_normals_posed.usda",
      "# The tubes of skel_normals.usda without a skeleton: the bent points and their normals.",
      posed_tube("Vertex", -1.1, 1.2, vertex) + posed_tube("FaceVarying", 1.1, 1.2, face_varying) +
      posed_tube("Rigid", -1.1, -1.2, vertex, rigid=True) + posed_tube("Instance", 1.1, -1.2, vertex))
write("skel_normals_per_face.usda",
      "# Normals per face (one tube has indexed primvars:normals) and per mesh on a skeleton. UsdSkel moves\n"
      "# those of a rigid binding; with joint weights per point it cannot, and the tube renders as one\n"
      "# without normals (faceted).\n"
      "# skel_normals_per_face_posed.usda has the same tubes without a skeleton.",
      BENT + skinned_tube("RigidIndexed", -1.1, 1.2, indexed, rigid=True) +
      skinned_tube("RigidConstant", 1.1, 1.2, constant, rigid=True) +
      skinned_tube("Uniform", -1.1, -1.2, uniform) + skinned_tube("Constant", 1.1, -1.2, constant))
write("skel_normals_per_face_posed.usda",
      "# The tubes of skel_normals_per_face.usda without a skeleton: the bent points, and the normals that\n"
      "# UsdSkel can move.",
      posed_tube("RigidIndexed", -1.1, 1.2, indexed, rigid=True) +
      posed_tube("RigidConstant", 1.1, 1.2, constant, rigid=True) +
      posed_tube("Uniform", -1.1, -1.2, none) + posed_tube("Constant", 1.1, -1.2, none))

# Motion blur: a turning joint, and the same turn as a transform.
SHUTTER = "        double shutter:open = 0\n        double shutter:close = 1\n"
# The points move on straight lines between the samples of the shutter: more of them, a rounder path.
TURNS = {time: BEND * time / 2 for time in (0, 1, 1.25, 1.5, 1.75, 2)}


def samples(value):
    return ".timeSamples = {" + ", ".join(f"{time}: {value(turn)}" for time, turn in TURNS.items()) + "}"


write("motion_skel_normals.usda",
      "# Motion blur (docs/motion_blur.md) of skinned normals: a tube that follows a turning joint, rendered\n"
      "# at time 1 with the shutter [0, 1]. motion_skel_normals_xform.usda turns the same tube by its\n"
      "# transform.",
      rig(samples(lambda turn: f"[(1, 0, 0, 0), {quaternion(turn)}]")) +
      skinned_tube("Turning", 0, 0, vertex, rigid=True), SHUTTER)
write("motion_skel_normals_xform.usda",
      "# The tube of motion_skel_normals.usda without a skeleton, turned by its transform.",
      f'\ndef Xform "Turning"\n{{\n{placed(0, 0)}' +
      tube(POINTS, vertex(NORMALS, FACE_NORMALS) +
           f"        float xformOp:rotateZ{samples(number)}\n" +
           '        uniform token[] xformOpOrder = ["xformOp:rotateZ"]\n', False) + "}\n", SHUTTER)
