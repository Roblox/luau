-- Reduced from TextOverlayDisplay.story.lua. The indexer on React's forward-ref
-- component type makes P inference reject a supplied optional prop, although
-- the table itself is assignable to TextOverlayDisplayProps.

type ReactElement<P, T> = { type: T, props: P?, key: string | number | nil, ref: any }
type ReactNode = nil | boolean | number | string | ReactElement<any, any> | { ReactNode? }
type FunctionComponent<P> = (P, any) -> ReactNode
type ClassComponent<P> = { props: P, render: (ClassComponent<P>) -> ReactNode }
type AbstractComponent<P, T> = { render: (P, T) -> ReactNode, [string]: any }

type CreateElement = <P, T>(
	FunctionComponent<P> | ClassComponent<P> | AbstractComponent<P, T>,
	P?,
	...ReactNode
) -> ReactElement<P, T>

local createElement: CreateElement = (function(component, props)
	return { type = component, props = props, key = nil, ref = nil }
end) :: any

type TextOverlayDisplayProps = {
	draggable: boolean?,
}

local function TextOverlayDisplay(props: TextOverlayDisplayProps): ReactNode
	return nil
end

local _element = createElement(TextOverlayDisplay, {
	draggable = true,
})
