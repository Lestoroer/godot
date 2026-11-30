// lestoroer#sun: Direct sun visibility of a cutaway room, independent of the shadow-map resolution.
int sun_room_at(uint first, uint end, vec3 world_point, int previous, out vec3 local_point) {
	for (uint i = first; i < end; i++) {
		if (int(i) == previous) {
			continue;
		}
		vec3 p = (sun_rooms.data[i].world_to_room * vec4(world_point, 1.0)).xyz;
		if (all(greaterThanEqual(p, sun_rooms.data[i].inner_min.xyz)) && all(lessThanEqual(p, sun_rooms.data[i].inner_max.xyz))) {
			local_point = p;
			return int(i);
		}
	}
	local_point = vec3(0.0);
	return -1;
}

bool sun_room_blocks(uint first, uint end, vec3 point, vec3 direction) {
	vec3 p;
	int index = sun_room_at(first, end, point, -1, p);
	for (uint crossed = 0u; index >= 0 && crossed < end - first; crossed++) {
		SunRoom room = sun_rooms.data[index];
		vec3 d = mat3(room.world_to_room) * direction;
		vec3 lo = room.inner_min.xyz - vec3(room.walls.x, 0.0, room.walls.z);
		vec3 hi = room.inner_max.xyz + vec3(room.walls.y, 0.0, room.walls.w);
		vec3 distance_to_face = mix(lo, hi, greaterThan(d, vec3(0.0))) - p;
		vec3 t = mix(vec3(1e30), abs(distance_to_face) / max(abs(d), vec3(1e-20)), greaterThan(abs(d), vec3(1e-12)));
		int axis = t.y <= min(t.x, t.z) ? 1 : (t.x < t.z ? 0 : 2);

		if (end - first > 1u) {
			float t_exit = axis == 1 ? t.y : (axis == 0 ? t.x : t.z);
			point += direction * (t_exit + 0.0001);
			int next = sun_room_at(first, end, point, index, p);
			if (next >= 0) {
				index = next;
				continue;
			}
		}
		// At a real wall (including openings) or floor the ordinary shadow map decides.
		if (axis == 1) {
			return d.y > 0.0;
		}
		if (axis == 0) {
			return (d.x > 0.0 ? room.walls.y : room.walls.x) == 0.0;
		}
		return (d.z > 0.0 ? room.walls.w : room.walls.z) == 0.0;
	}
	return false;
}
