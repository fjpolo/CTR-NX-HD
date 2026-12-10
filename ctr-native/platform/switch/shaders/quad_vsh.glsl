#version 460
// CTR-NX: cuadrado de pantalla completa sin búfer de vértices (TriangleStrip de 4 vértices).
layout(location = 0) out vec2 v_pos; // 0..1; v_pos.y = 0 cae en la ÚLTIMA fila del destino: las copias usan mode.y = 1

void main()
{
	vec2 p = vec2((gl_VertexID & 1) != 0 ? 1.0 : -1.0, (gl_VertexID & 2) != 0 ? 1.0 : -1.0);
	v_pos = p * 0.5 + 0.5;
	gl_Position = vec4(p, 0.0, 1.0);
}
