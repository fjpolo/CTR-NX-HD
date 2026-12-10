#version 460
// CTR-NX: menú del port (Dear ImGui) sobre la imagen del swapchain; posiciones en píxeles de pantalla.
layout(location = 0) in vec2 inPos;
layout(location = 1) in vec2 inUV;
layout(location = 2) in vec4 inColor;

layout(std140, binding = 0) uniform UiParams
{
	vec4 scale; // x: 2/ancho, y: 2/alto
};

layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vColor;

void main()
{
	// NDC y = +1 es la primera fila de la imagen (igual que en quad_vsh: v_pos.y = 0 cae en la última).
	gl_Position = vec4(inPos.x * scale.x - 1.0, 1.0 - inPos.y * scale.y, 0.0, 1.0);
	vUV = inUV;
	vColor = inColor;
}
