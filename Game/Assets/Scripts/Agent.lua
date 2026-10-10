
function OnCreate(entity)

	Entity.AddPatrolAgent(entity, 10, Vec3.new(0.0,0.0,0.0),3.0)
	Entity.AddHealth(entity, 100)
        local mesh = entity:GetChildByName("Enemy Mesh")
    if mesh == nil then
        return
    end
    
    Animation.SetLooping(mesh, true)

end


function OnUpdate(entity, dt)

    local health = Entity.GetHealth(entity)
    if health ~= nil and health.health <= 0.0 then
        entity:DestroyEntity()
        return
    end

    local mesh = entity:GetChildByName("Enemy Mesh")
    if mesh == nil then
        return
    end

    local authoredWalkSpeed = 1.8
    local velocity = Physics.GetLinearVelocity(entity)

    local horizontalSpeed = math.sqrt(
        velocity.x * velocity.x +
        velocity.z * velocity.z
    )

    if horizontalSpeed < 0.05 then
        Animation.Play(mesh, "Idle")
        Animation.SetSpeed(mesh, 1.0)
    else
        local playbackSpeed =
            horizontalSpeed / authoredWalkSpeed

        playbackSpeed = math.max(
            0.25,
            math.min(playbackSpeed, 2.5)
        )

        Animation.Play(mesh, "RunForward")
        Animation.SetSpeed(mesh, playbackSpeed)
    end
end