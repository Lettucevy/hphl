# math3d - HP-HL 3D Linear Algebra & Math Library

Official high-performance 3D linear algebra and vector math library for the HP-HL programming language.

## Modules & Types

- `Vec2`: 2D vector with `Add`, `Sub`, `Mul`, `Div`, `Dot`, `Length`, `Normalize`, `Distance`, `Lerp`.
- `Vec3`: 3D vector with `Add`, `Sub`, `Mul`, `Div`, `Dot`, `Cross`, `Length`, `Normalize`, `Reflect`.
- `Vec4`: 4D homogeneous vector.
- `Mat4`: 4x4 matrix supporting Column-Major layout (Vulkan/GLSL compliant), `Perspective`, `Ortho`, `LookAt`, `Translation`, `RotationX/Y/Z`, `Scaling`, `Mul`, `TransformPoint`, `TransformVector`, `WriteF32ColumnMajor`.
- `Quat`: Quaternion rotations, `FromAxisAngle`, `FromEuler`, `Slerp`, `ToMat4`.
- `Ray`: 3D ray with `GetPoint`, `IntersectsSphere`.
- `AABB`: Axis-aligned bounding box with `ContainsPoint`, `IntersectsAABB`, `IntersectsRay`.
- `Color`: RGBA color representations with 32-bit packing (`PackABGR`, `PackRGBA`) for immediate rendering.

## Performance

All primitives are `struct` value types (stack/registers, zero GC pressure),
so hot math loops stay allocation-free and LLVM-vectorizable. Prefer `in`
parameters for read-only operands (zero copies). See
`docs/performance_guide.md` (golden rule: `struct` vs `class`).

## Usage

```hphl
import math3d;

void Main() {
  Vec3 pos = new Vec3(0.0, 1.0, 0.0);
  Mat4 view = Mat4.LookAt(new Vec3(0.0, 0.0, 5.0), pos, new Vec3(0.0, 1.0, 0.0));
  Mat4 proj = Mat4.Perspective(DegToRad(60.0), 16.0 / 9.0, 0.1, 100.0);
}
```
