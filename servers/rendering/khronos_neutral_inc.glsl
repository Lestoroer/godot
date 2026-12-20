// lestoroer#khronos-neutral
// Khronos PBR Neutral, operating on linear RGB before display encoding.
vec3 tonemap_khronos_neutral(vec3 color, vec3 curve) {
	float lowest = min(color.r, min(color.g, color.b));
	float offset = lowest < 0.08 ? lowest - 6.25 * lowest * lowest : 0.04;
	color -= offset * curve.x;

	float peak = max(color.r, max(color.g, color.b));
	float start = curve.y;
	if (peak < start) {
		return color;
	}

	float d = 1.0 - start;
	float new_peak = 1.0 - d * d / (peak + d - start);
	color *= new_peak / peak;
	float desaturation = 1.0 - 1.0 / (curve.z * (peak - new_peak) + 1.0);
	return mix(color, vec3(new_peak), desaturation);
}
