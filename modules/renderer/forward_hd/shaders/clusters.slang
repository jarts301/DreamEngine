// Draws a part cluster by cluster with task and mesh shaders, where the graphics card has them (ADR
// 0194). Included after the shaders that draw the part otherwise, whose vertex_main works out each
// vertex here too, so both ways put it at the same place.
//
// The task shader looks at 32 clusters at a time and leaves out those out of view, and those whose
// triangles all face away. The mesh shader gives the triangles of one that is left.

// forward_renderer.cpp fills this: one part.
struct ClusterDraw {
    // As InstanceData, or in the first pass, as hd_prepass.slang reads an instance.
    float4 instance[10];
    // What the camera sees, in the model's space: inside, dot(plane.xyz, p) + plane.w is 0 or more.
    float4 planes[5];
    // The camera in the model's space. w: 1 to leave out clusters that face away.
    float4 eye;
    // The part's first cluster, how many it has, and where the vertices and the triangles of the
    // model's clusters start, in elements.
    uint4 counts;
};
[[vk::binding(8, 0)]]
ConstantBuffer<ClusterDraw> cluster_draw : register(b2);

// As renderer::MeshClusters lays them out. A cluster is three elements: the ball around it; the cone
// of its triangles' normals; and its first vertex, its first triangle, and how many of each.
[[vk::binding(10, 0)]]
StructuredBuffer<uint4> clusters : register(t8);
// renderer::MeshVertex, 14 numbers each.
[[vk::binding(11, 0)]]
StructuredBuffer<float> mesh_vertices : register(t9);

static const uint k_clusters_per_task = 32;

struct ClusterTask {
    uint clusters[k_clusters_per_task];
};
groupshared ClusterTask cluster_task;

bool cluster_seen(uint cluster) {
    const float4 ball = asfloat(clusters[cluster * 3]);
    for (int plane = 0; plane < 5; ++plane) {
        if (dot(cluster_draw.planes[plane].xyz, ball.xyz) + cluster_draw.planes[plane].w < -ball.w) {
            return false;
        }
    }
    const float4 cone = asfloat(clusters[cluster * 3 + 1]);
    const float3 way = ball.xyz - cluster_draw.eye.xyz;
    return cluster_draw.eye.w < 0.5 || dot(way, cone.xyz) < cone.w * length(way) + ball.w;
}

// One thread, so that the clusters stay in order, and what is drawn is the same in every frame.
[shader("amplification")]
[numthreads(1, 1, 1)]
void task_main(uint3 group : SV_GroupID) {
    const uint first = group.x * k_clusters_per_task;
    const uint last = min(first + k_clusters_per_task, cluster_draw.counts.y);
    uint count = 0;
    for (uint index = first; index < last; ++index) {
        const uint cluster = cluster_draw.counts.x + index;
        if (cluster_seen(cluster)) {
            cluster_task.clusters[count] = cluster;
            ++count;
        }
    }
    DispatchMesh(count, 1, 1, cluster_task);
}

VertexOutput cluster_vertex(uint vertex) {
    const uint at = vertex * 14;
    VertexInput input;
    input.position = float3(mesh_vertices[at], mesh_vertices[at + 1], mesh_vertices[at + 2]);
    input.normal = float3(mesh_vertices[at + 3], mesh_vertices[at + 4], mesh_vertices[at + 5]);
    input.uv = float2(mesh_vertices[at + 6], mesh_vertices[at + 7]);
    input.tangent = float4(mesh_vertices[at + 8], mesh_vertices[at + 9], mesh_vertices[at + 10],
                           mesh_vertices[at + 11]);
    input.model_x = cluster_draw.instance[0];
    input.model_y = cluster_draw.instance[1];
    input.model_z = cluster_draw.instance[2];
    input.model_w = cluster_draw.instance[3];
#if defined(DREAM_CLUSTERS_PREPASS)
    input.last_x = cluster_draw.instance[4];
    input.last_y = cluster_draw.instance[5];
    input.last_z = cluster_draw.instance[6];
    input.normal_x = cluster_draw.instance[7];
    input.normal_y = cluster_draw.instance[8];
    input.normal_z = cluster_draw.instance[9];
#else
    input.normal_x = cluster_draw.instance[4];
    input.normal_y = cluster_draw.instance[5];
    input.normal_z = cluster_draw.instance[6];
    input.base_color = cluster_draw.instance[7];
    input.material = cluster_draw.instance[8];
    input.emissive = cluster_draw.instance[9];
#endif
    return vertex_main(input);
}

[shader("mesh")]
[numthreads(64, 1, 1)]
[outputtopology("triangle")]
void mesh_main(uint thread : SV_GroupThreadID, uint3 group : SV_GroupID,
               in payload ClusterTask task, out vertices VertexOutput out_vertices[64],
               out indices uint3 out_triangles[124]) {
    const uint4 cluster = clusters[task.clusters[group.x] * 3 + 2];
    SetMeshOutputCounts(cluster.z, cluster.w);
    if (thread < cluster.z) {
        const uint at = cluster.x + thread;
        out_vertices[thread] =
            cluster_vertex(clusters[cluster_draw.counts.z + at / 4][at % 4]);
    }
    for (uint triangle = thread; triangle < cluster.w; triangle += 64) {
        const uint at = cluster.y + triangle;
        const uint packed = clusters[cluster_draw.counts.w + at / 4][at % 4];
        out_triangles[triangle] = uint3(packed & 255, (packed >> 8) & 255, (packed >> 16) & 255);
    }
}
